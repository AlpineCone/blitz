#include "backend/x86/fastGenerator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <string>
#include <utility>

// Whole functions in the fast generator.
namespace blitz::x86
{

using lil::PassKind;
using lil::TrapReason;
using lil::ValueKind;

namespace
{

constexpr std::int32_t WordSize = 8;

// The preserved registers always have the same place in the frame, right below rbp.
constexpr std::array PreservedRegisters = {Register::Rbx, Register::R12, Register::R13,
                                           Register::R14, Register::R15};
constexpr std::uint64_t PreservedSize = PreservedRegisters.size() * WordSize;

bool contains(std::uint32_t registers, Register reg)
{
    return (registers >> static_cast<unsigned>(reg) & 1) != 0;
}

Address preservedPlace(std::size_t index)
{
    return {.base = Register::Rbp,
            .displacement = -WordSize * (static_cast<std::int32_t>(index) + 1)};
}

} // namespace

FastGenerator::FastGenerator(const CpuFeatures& cpu) : features(cpu) {}

void FastGenerator::unsupported(std::string_view what)
{
    errors.push_back(
        {.instruction = currentInstruction,
         .message = std::format("the x86-64 generator does not support {} yet", what)});
}

bool FastGenerator::isSupported(Type type) const
{
    if (type.isInt())
    {
        return type.intWidth() <= 64;
    }
    if (type.isFloat())
    {
        return type.floatKind() == FloatKind::F32 || type.floatKind() == FloatKind::F64;
    }
    return type.isPointer();
}

bool FastGenerator::checkTypes(Instruction instruction)
{
    const auto check = [&](Value value)
    {
        if (isSupported(typeOf(value)))
        {
            return true;
        }
        unsupported(std::format("values of type `{}`", typeOf(value).toString()));
        return false;
    };
    return std::ranges::all_of(function->operands(instruction), check) &&
           std::ranges::all_of(function->results(instruction), check);
}

codegen::FunctionCode FastGenerator::generate(const lil::Function& newFunction)
{
    codegen::FunctionCode result;
    if (newFunction.hasFloating())
    {
        lil::Function placed = newFunction;
        lil::placeFloating(placed);
        return generate(placed);
    }
    start(newFunction);
    if (errors.empty())
    {
        receiveParameters();
        for (std::uint32_t position = 0; position < plan->order().size(); ++position)
        {
            generateBlock(position);
        }
    }
    if (tracker.frame.isTooLarge())
    {
        currentInstruction = {};
        unsupported("stack frames of more than one gigabyte");
    }
    if (errors.empty())
    {
        finish(result);
    }
    result.errors = std::exchange(errors, {});
    return result;
}

void FastGenerator::start(const lil::Function& newFunction)
{
    function = &newFunction;
    currentInstruction = {};
    currentPosition = 0;
    joined = {};
    code.clear();
    encoder.clear();
    plan.emplace(newFunction);
    tracker.begin(*plan, newFunction.valueCapacity(), PreservedSize);
    structReturnSlot = 0;
    scratchSlot = 0;
    usesExit = false;
    trapExits.clear();
    tailExits.clear();
    jumpTables.clear();
    slotOffsets.clear();
    for (const lil::SlotData& slot : newFunction.slots())
    {
        const std::uint64_t extra = slot.alignment > 16 ? slot.alignment - 16 : 0;
        const std::int32_t lowest =
            tracker.frame.allocate(slot.size + extra, std::min<std::uint64_t>(slot.alignment, 16));
        slotOffsets.push(lowest + static_cast<std::int32_t>(extra));
    }
    blockLabels.clear();
    for (std::size_t count = plan->order().size(); count > 0; --count)
    {
        blockLabels.push(encoder.newLabel());
    }
    exitLabel = encoder.newLabel();
    ownLayout = layoutCall(newFunction.signature());
    (void)checkCall(newFunction.signature(), ownLayout);
    for (const Value parameter : newFunction.parameters())
    {
        if (!isSupported(typeOf(parameter)))
        {
            unsupported(std::format("values of type `{}`", typeOf(parameter).toString()));
        }
    }
}

void FastGenerator::receiveParameters()
{
    const lil::Signature& signature = function->signature();
    const auto parameters = function->parameters();
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        const Value parameter = parameters[index];
        const Place& place = ownLayout.parameters[index];
        const PassKind pass = signature.parameters[index].pass;
        if (pass == PassKind::StructReturn && signature.results.empty())
        {
            // The caller gets the address back.
            structReturnSlot = tracker.frame.allocate(WordSize, WordSize);
            encoder.emitStore(Form::MovRmReg, Width::Bits64,
                              Address{.base = Register::Rbp, .displacement = structReturnSlot},
                              place.reg);
        }
        if (plan->useCount(parameter) == 0 || pass == PassKind::ByValue)
        {
            continue;
        }
        if (place.isInMemory())
        {
            tracker.defineAt(parameter, 2 * WordSize + static_cast<std::int32_t>(place.stackOffset),
                             storageFor(typeOf(parameter)));
        }
        else
        {
            define(parameter, place.reg);
        }
    }
    // The address of a struct is known, but needs a register that nothing else arrived in.
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (signature.parameters[index].pass == PassKind::ByValue &&
            plan->useCount(parameters[index]) != 0)
        {
            const Register reg = newGeneral();
            encoder.emit(Form::Lea, Width::Bits64, reg,
                         Address{.base = Register::Rbp,
                                 .displacement =
                                     2 * WordSize + static_cast<std::int32_t>(
                                                        ownLayout.parameters[index].stackOffset)});
            define(parameters[index], reg);
        }
    }
    tracker.finishInstruction();
}

void FastGenerator::generateBlock(std::uint32_t position)
{
    const lil::Block block = plan->order()[position];
    // Registers survive from the block above if there is no other way to get here.
    bool keepsRegisters = position == 0;
    if (position != 0 && plan->edgeCount(block) == 1)
    {
        lil::forEachSuccessor(*function, plan->order()[position - 1],
                              [&](lil::Block successor) { keepsRegisters |= successor == block; });
    }
    currentPosition = position;
    tracker.startBlock(position, keepsRegisters);
    encoder.bind(blockLabels[position]);
    for (const Instruction instruction : function->instructions(block))
    {
        currentInstruction = instruction;
        if (lil::operationInfo(function->opcode(instruction)).has(lil::Trait::Terminator) &&
            !function->targets(instruction).empty())
        {
            tracker.storeLive();
        }
        generateInstruction(instruction);
    }
    tracker.finishBlock();
}

// Whether the next instruction can include this one, so that it needs no code of its own.
bool FastGenerator::canJoinNext(Instruction instruction) const
{
    const Opcode opcode = function->opcode(instruction);
    if (opcode != Opcode::Compare && opcode != Opcode::FCompare && opcode != Opcode::PtrAdd)
    {
        return false;
    }
    const Value result = function->result(instruction);
    const Instruction next = function->next(instruction);
    if (!next.isValid() || plan->useCount(result) != 1)
    {
        return false;
    }
    const Opcode nextOpcode = function->opcode(next);
    const auto operands = function->operands(next);
    if (opcode == Opcode::PtrAdd)
    {
        return (nextOpcode == Opcode::Load && operands[0] == result) ||
               (nextOpcode == Opcode::Store && operands[1] == result);
    }
    return (nextOpcode == Opcode::Branch || nextOpcode == Opcode::Select) && operands[0] == result;
}

void FastGenerator::generateInstruction(Instruction instruction)
{
    using enum Opcode;
    const Opcode opcode = function->opcode(instruction);
    const auto operands = function->operands(instruction);
    if (!checkTypes(instruction))
    {
        return;
    }
    if (!errors.empty())
    {
        // Values can be missing after an error. The other instructions are only checked.
        return;
    }
    if (lil::operationInfo(opcode).isPure())
    {
        const auto isUnused = [&](Value result) { return plan->useCount(result) == 0; };
        if (std::ranges::all_of(function->results(instruction), isUnused))
        {
            tracker.consume(operands);
            tracker.finishInstruction();
            return;
        }
        if (canJoinNext(instruction))
        {
            joined = instruction;
            return;
        }
    }
    if (joined.isValid())
    {
        tracker.consume(function->operands(joined));
    }
    tracker.consume(operands);

    switch (opcode)
    {
    case Erased:
        break;
    case Add:
        generateBinary(instruction, Form::AddRmReg, true);
        break;
    case Sub:
        generateBinary(instruction, Form::SubRmReg, false);
        break;
    case And:
        generateBinary(instruction, Form::AndRmReg, true);
        break;
    case Or:
        generateBinary(instruction, Form::OrRmReg, true);
        break;
    case Xor:
        generateBinary(instruction, Form::XorRmReg, true);
        break;
    case Mul:
        generateMultiply(instruction);
        break;
    case AddTrapS:
    case AddTrapU:
    case SubTrapS:
    case SubTrapU:
    case MulTrapS:
    case MulTrapU:
    case AddSatS:
    case AddSatU:
    case SubSatS:
    case SubSatU:
    case MulSatS:
    case MulSatU:
    case AddOverflowS:
    case AddOverflowU:
    case SubOverflowS:
    case SubOverflowU:
    case MulOverflowS:
    case MulOverflowU:
        generateOverflow(instruction);
        break;
    case AddCarry:
    case SubBorrow:
        generateCarry(instruction);
        break;
    case MulWideS:
    case MulWideU:
        generateWideMultiply(instruction);
        break;
    case DivS:
    case DivU:
    case RemS:
    case RemU:
        generateDivision(instruction);
        break;
    case Abs:
        generateAbs(instruction);
        break;
    case MinS:
    case MinU:
    case MaxS:
    case MaxU:
        generateMinMax(instruction);
        break;
    case Shl:
    case ShrS:
    case ShrU:
        generateShift(instruction);
        break;
    case RotL:
    case RotR:
        generateRotate(instruction);
        break;
    case FunnelL:
    case FunnelR:
        generateFunnel(instruction);
        break;
    case PopCount:
        generatePopCount(instruction);
        break;
    case Clz:
    case Ctz:
        generateCount(instruction);
        break;
    case ByteSwap:
        generateByteSwap(instruction);
        break;
    case BitReverse:
        generateBitReverse(instruction);
        break;
    case Compare:
    case FCompare:
    {
        const FlagTest test = compare(instruction);
        const Register reg = newGeneral();
        setFromFlags(reg, test);
        defineResult(instruction, reg);
        break;
    }
    case FAdd:
        generateFloatBinary(instruction, Form::FloatAdd);
        break;
    case FSub:
        generateFloatBinary(instruction, Form::FloatSub);
        break;
    case FMul:
        generateFloatBinary(instruction, Form::FloatMul);
        break;
    case FDiv:
        generateFloatBinary(instruction, Form::FloatDiv);
        break;
    case FRem:
        generateFloatRemainder(instruction);
        break;
    case Fma:
        generateMultiplyAdd(instruction);
        break;
    case FSqrt:
        generateSquareRoot(instruction);
        break;
    case FNeg:
    case FAbs:
    case FCopySign:
        generateSignChange(instruction);
        break;
    case FRound:
        generateRound(instruction);
        break;
    case FMin:
    case FMax:
    case FMinNum:
    case FMaxNum:
        generateFloatMinMax(instruction);
        break;
    case FClass:
        generateFloatClass(instruction);
        break;
    case SExt:
    case ZExt:
        generateExtension(instruction);
        break;
    case FConvert:
        generateFloatConvert(instruction);
        break;
    case IToFS:
    case IToFU:
        generateIntToFloat(instruction);
        break;
    case FToIS:
    case FToIU:
    case FToITrapS:
    case FToITrapU:
        generateFloatToInt(instruction);
        break;
    case Bitcast:
        generateBitcast(instruction);
        break;
    case Trunc:
    case PtrAddr:
    case PtrExpose:
    case PtrFromInt:
    case Freeze:
        generateCopy(instruction);
        break;
    case Select:
        generateSelect(instruction);
        break;
    case Load:
    case AtomicLoad: // Ordinary loads keep every order that a load can ask for.
        generateLoad(instruction);
        break;
    case Store:
        generateStore(instruction);
        break;
    case MemCopy:
    case MemMove:
        generateMemCopy(instruction);
        break;
    case MemFill:
        generateMemFill(instruction);
        break;
    case StackAlloc:
    case StackSave:
    case StackRestore:
        generateStack(instruction);
        break;
    case LifetimeStart:
    case LifetimeEnd:
    case Assume:
        break;
    case Prefetch:
    case PrefetchWrite:
        generatePrefetch(instruction);
        break;
    case PtrAdd:
        generatePtrAdd(instruction);
        break;
    case TlsAddr:
        generateThreadAddress(instruction);
        break;
    case AtomicStore:
        generateAtomicStore(instruction);
        break;
    case AtomicRmw:
        generateAtomicUpdate(instruction);
        break;
    case AtomicCas:
        generateCompareExchange(instruction);
        break;
    case Fence:
        // Weaker orders only restrict the compiler.
        if (function->info(instruction).ordering == lil::Ordering::SequentiallyConsistent)
        {
            encoder.emit(Form::Mfence);
        }
        break;
    case Call:
    case CallIndirect:
        generateCall(instruction);
        break;
    case Jump:
    case Branch:
        generateBranch(instruction);
        break;
    case Switch:
        generateSwitch(instruction);
        break;
    case Return:
        generateReturn(instruction);
        break;
    case TailCall:
    case TailCallIndirect:
        generateTailCall(instruction);
        break;
    case Trap:
        generateTrap(function->info(instruction).detailAs<TrapReason>());
        break;
    case Unwind:
        if (function->signature().neverUnwinds)
        {
            generateTrap(TrapReason::Unwind);
            break;
        }
        unsupported("unwinding");
        break;
    case Unreachable:
        encoder.emit(Form::Ud2);
        break;
    case Invoke:
    case InvokeIndirect:
        unsupported("unwinding");
        break;
    case Splat:
    case Extract:
    case Insert:
    case Shuffle:
    case Reduce:
    case VScale:
    case LoadMasked:
    case StoreMasked:
    case LoadGather:
    case StoreScatter:
        unsupported("vector operations");
        break;
    }
    joined = {};
    tracker.finishInstruction();
}

// Restores what the caller expects to keep, except the return address.
void FastGenerator::writeEpilogue(std::uint32_t saved)
{
    for (std::size_t index = 0; index < PreservedRegisters.size(); ++index)
    {
        if (contains(saved, PreservedRegisters[index]))
        {
            encoder.emit(Form::MovRegRm, Width::Bits64, PreservedRegisters[index],
                         preservedPlace(index));
        }
    }
    encoder.emit(Form::Leave);
}

// Adds what stands behind the blocks, and puts the start of the function in front, whose
// content is only known now.
void FastGenerator::finish(codegen::FunctionCode& result)
{
    const std::uint32_t saved = tracker.usedRegisters() & TrackedMachine::preserved;
    encoder.bind(exitLabel);
    if (usesExit)
    {
        writeEpilogue(saved);
        encoder.emit(Form::Ret);
    }
    for (const TailExit& exit : tailExits)
    {
        encoder.bind(exit.label);
        writeEpilogue(saved);
        if (exit.callee.isValid())
        {
            encoder.jump(exit.callee);
        }
        else
        {
            encoder.emit(Form::JmpRm, Width::Bits64, Register::R11);
        }
    }
    for (const TrapExit& exit : trapExits)
    {
        encoder.bind(exit.label);
        generateTrap(exit.reason);
    }
    for (const JumpTable& table : jumpTables)
    {
        encoder.bind(table.label);
        for (const Label target : table.targets)
        {
            encoder.writeTableEntry(table.label, target);
        }
    }

    const std::size_t bodySize = code.size();
    encoder.emit(Form::Push, Width::Bits64, Register::Rbp);
    encoder.emitStore(Form::MovRmReg, Width::Bits64, Register::Rbp, Register::Rsp);
    const bool needsFrame = saved != 0 || tracker.frame.size() != PreservedSize;
    // Calls need an aligned stack pointer, which it is again after pushing rbp.
    if (needsFrame)
    {
        encoder.emitImmediate(Form::SubRmImm, Width::Bits64, Register::Rsp,
                              static_cast<std::int64_t>(alignTo(tracker.frame.size(), 16)));
    }
    for (std::size_t index = 0; index < PreservedRegisters.size(); ++index)
    {
        if (contains(saved, PreservedRegisters[index]))
        {
            encoder.emitStore(Form::MovRmReg, Width::Bits64, preservedPlace(index),
                              PreservedRegisters[index]);
        }
    }
    const auto bytes = code.bytes();
    const std::size_t startSize = bytes.size() - bodySize;
    result.bytes.reserve(bytes.size());
    result.bytes.insert(result.bytes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(bodySize),
                        bytes.end());
    result.bytes.insert(result.bytes.end(), bytes.begin(),
                        bytes.begin() + static_cast<std::ptrdiff_t>(bodySize));
    result.relocations.assign(code.relocations().begin(), code.relocations().end());
    for (object::Relocation& relocation : result.relocations)
    {
        relocation.offset += startSize;
    }
}

} // namespace blitz::x86
