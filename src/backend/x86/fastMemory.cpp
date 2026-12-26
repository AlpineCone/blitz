#include "backend/x86/fastGenerator.hpp"

#include <array>
#include <bit>

// Memory accesses and atomics in the fast generator.
namespace blitz::x86
{

using lil::CombineKind;
using lil::Flag;
using lil::Ordering;
using enum Signedness;

namespace
{

// The largest block that is copied or filled without a loop.
constexpr std::uint64_t LargestInline = 128;

Width widthForBytes(std::uint64_t size)
{
    return size == 1   ? Width::Bits8
           : size == 2 ? Width::Bits16
           : size == 4 ? Width::Bits32
                       : Width::Bits64;
}

} // namespace

Width FastGenerator::memoryWidth(Type type) const
{
    return widthForBytes(lil::accessSize(type, function->module().layout()));
}

Register FastGenerator::useForMemory(Value value)
{
    const Type type = typeOf(value);
    if (!type.isInt() || nativeWidth(type.intWidth()))
    {
        return use(value);
    }
    return takeExtended(value, Unsigned);
}

void FastGenerator::loadFrom(Register reg, const Address& address, Type type)
{
    if (isVector(reg))
    {
        encoder.emit(storageFor(type).size == 16 ? Form::MovupsRegRm : Form::FloatLoad,
                     floatWidth(type), reg, address);
        return;
    }
    const Width width = memoryWidth(type);
    const Form form = width == Width::Bits8    ? Form::MovzxRegRm8
                      : width == Width::Bits16 ? Form::MovzxRegRm16
                                               : Form::MovRegRm;
    encoder.emit(form, width == Width::Bits64 ? Width::Bits64 : Width::Bits32, reg, address);
}

void FastGenerator::generateLoad(Instruction instruction)
{
    const Value result = function->result(instruction);
    const Address address = addressOf(function->operands(instruction)[0]);
    if (isLongDouble(typeOf(result)))
    {
        const std::int32_t slot = tracker.defineInSlot(result, storageFor(typeOf(result)));
        copyLongDouble({.base = Register::Rbp, .displacement = slot}, address);
        return;
    }
    const Register reg = newRegister(typeOf(result));
    loadFrom(reg, address, typeOf(result));
    define(result, reg);
}

void FastGenerator::copyLongDouble(const Address& to, const Address& from)
{
    encoder.emit(Form::X87LoadExtended, Width::Bits32, from);
    encoder.emit(Form::X87StoreExtended, Width::Bits32, to);
}

void FastGenerator::storeValue(const Address& address, Value value)
{
    const Type type = typeOf(value);
    if (isLongDouble(type))
    {
        copyLongDouble(address, {.base = Register::Rbp, .displacement = tracker.store(value)});
        return;
    }
    if (storageFor(type).size == 16)
    {
        encoder.emitStore(Form::MovupsRmReg, Width::Bits32, address, use(value));
        return;
    }
    const Width width = memoryWidth(type);
    const std::optional<std::uint64_t> bits = function->constantWord(value);
    if (bits && (width != Width::Bits64 || *bits == static_cast<std::uint64_t>(std::int64_t{
                                                        static_cast<std::int32_t>(*bits)})))
    {
        encoder.emitImmediate(Form::MovRmImm, width, address,
                              static_cast<std::int32_t>(static_cast<std::uint32_t>(*bits)));
        return;
    }
    if (bits)
    {
        const Register reg = newGeneral();
        encoder.loadConstant(reg, *bits);
        encoder.emitStore(Form::MovRmReg, width, address, reg);
        return;
    }
    const Register reg = useForMemory(value);
    encoder.emitStore(isVector(reg) ? Form::FloatStore : Form::MovRmReg, width, address, reg);
}

void FastGenerator::generateStore(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const Address address = addressOf(operands[1]);
    storeValue(address, operands[0]);
}

void FastGenerator::generatePtrAdd(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const std::uint64_t scale = function->info(instruction).immediate;
    const auto offset = function->constantWord(operands[1]);
    if (offset && *offset * scale == 0)
    {
        defineResult(instruction, take(operands[0]));
        return;
    }
    // The address calculation of a memory access does the same work.
    joined = instruction;
    const Address address = addressOf(function->result(instruction));
    joined = {};
    // Reuses the register of the base if nothing else needs it.
    const bool usesBase = address.base != Register::None && tracker.isDying(operands[0]) &&
                          tracker.registerOf(operands[0]) == address.base;
    if (usesBase && address.index == Register::None)
    {
        tracker.unpin(address.base);
        const Register reg = take(operands[0]);
        encoder.emitImmediate(Form::AddRmImm, Width::Bits64, reg, address.displacement);
        defineResult(instruction, reg);
        return;
    }
    const Register reg = newGeneral();
    encoder.emit(Form::Lea, Width::Bits64, reg, address);
    defineResult(instruction, reg);
}

// Copies with a few registers. If the ranges may overlap, all is read before writing.
void FastGenerator::copyBytes(const Address& to, const Address& from, std::uint64_t size,
                              bool mayOverlap)
{
    struct Piece
    {
        Register reg;
        std::int32_t offset;
        Width width;
    };

    SmallVector<Piece, 12> pieces;
    const auto load = [&](const Piece& piece)
    {
        encoder.emit(isVector(piece.reg) ? Form::MovupsRegRm : Form::MovRegRm, piece.width,
                     piece.reg, from.plus(piece.offset));
    };
    const auto store = [&](const Piece& piece)
    {
        encoder.emitStore(isVector(piece.reg) ? Form::MovupsRmReg : Form::MovRmReg, piece.width,
                          to.plus(piece.offset), piece.reg);
    };
    Register vector = Register::None;
    Register general = Register::None;
    std::uint64_t offset = 0;
    for (std::uint64_t part = 16; part != 0; part /= 2)
    {
        for (; size - offset >= part; offset += part)
        {
            Register& reg = part == 16 ? vector : general;
            if (mayOverlap || reg == Register::None)
            {
                reg = part == 16 ? newVector() : newGeneral();
            }
            const Piece piece{reg, static_cast<std::int32_t>(offset),
                              part == 16 ? Width::Bits32 : widthForBytes(part)};
            load(piece);
            if (mayOverlap)
            {
                pieces.push(piece);
            }
            else
            {
                store(piece);
            }
        }
    }
    for (const Piece& piece : pieces)
    {
        store(piece);
    }
}

void FastGenerator::generateMemCopy(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const bool mayOverlap = function->opcode(instruction) == Opcode::MemMove;
    if (const auto size = function->constantWord(operands[2]); size && *size <= LargestInline)
    {
        const Address to = addressOf(operands[0]);
        const Address from = addressOf(operands[1]);
        copyBytes(to, from, *size, mayOverlap);
        return;
    }
    takeInto(Register::Rdi, operands[0]);
    takeInto(Register::Rsi, operands[1]);
    takeInto(Register::Rcx, operands[2]);
    if (!mayOverlap)
    {
        encoder.emit(Form::RepMovsb);
        return;
    }
    // Copying upwards only destroys the source if the target starts inside it.
    const Register distance = newGeneral();
    copyRegister(distance, Register::Rdi, Width::Bits64);
    encoder.emit(Form::SubRegRm, Width::Bits64, distance, Register::Rsi);
    encoder.emit(Form::CmpRegRm, Width::Bits64, distance, Register::Rcx);
    const ShortJump isInside = encoder.jumpShortIf(Condition::Below);
    encoder.emit(Form::RepMovsb);
    const ShortJump done = encoder.jumpShort();
    encoder.bind(isInside);
    for (const Register pointer : {Register::Rdi, Register::Rsi})
    {
        encoder.emit(Form::Lea, Width::Bits64, pointer,
                     Address{.base = pointer, .index = Register::Rcx, .displacement = -1});
    }
    encoder.emit(Form::Std);
    encoder.emit(Form::RepMovsb);
    encoder.emit(Form::Cld);
    encoder.bind(done);
}

void FastGenerator::generateMemFill(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    const auto size = function->constantWord(operands[2]);
    const auto byte = function->constantWord(operands[1]);
    if (size && byte && *size <= LargestInline / 2)
    {
        const Address to = addressOf(operands[0]);
        const Register reg = newGeneral();
        encoder.loadConstant(reg, *byte * 0x0101010101010101);
        std::uint64_t offset = 0;
        for (std::uint64_t part = 8; part != 0; part /= 2)
        {
            for (; *size - offset >= part; offset += part)
            {
                encoder.emitStore(Form::MovRmReg, widthForBytes(part),
                                  to.plus(static_cast<std::int32_t>(offset)), reg);
            }
        }
        return;
    }
    takeInto(Register::Rdi, operands[0]);
    takeInto(Register::Rax, operands[1]);
    takeInto(Register::Rcx, operands[2]);
    encoder.emit(Form::RepStosb);
}

void FastGenerator::generateStack(Instruction instruction)
{
    const Opcode opcode = function->opcode(instruction);
    if (opcode == Opcode::StackSave)
    {
        const Register reg = newGeneral();
        copyRegister(reg, Register::Rsp, Width::Bits64);
        defineResult(instruction, reg);
        return;
    }
    const Value operand = function->operands(instruction)[0];
    if (opcode == Opcode::StackRestore)
    {
        copyRegister(Register::Rsp, use(operand), Width::Bits64);
        return;
    }
    const std::uint64_t alignment = function->info(instruction).alignment();
    const Register size = take(operand);
    encoder.emitImmediate(Form::AddRmImm, Width::Bits64, size, 15);
    encoder.emitImmediate(Form::AndRmImm, Width::Bits64, size, -16);
    encoder.emit(Form::SubRegRm, Width::Bits64, Register::Rsp, size);
    if (alignment > 16)
    {
        const Register mask = newGeneral();
        encoder.loadConstant(mask, 0 - alignment);
        encoder.emit(Form::AndRegRm, Width::Bits64, Register::Rsp, mask);
    }
    copyRegister(size, Register::Rsp, Width::Bits64);
    defineResult(instruction, size);
}

void FastGenerator::generatePrefetch(Instruction instruction)
{
    const bool isWrite = function->opcode(instruction) == Opcode::PrefetchWrite &&
                         features.has(CpuFeature::Prefetchw);
    encoder.emit(isWrite ? Form::PrefetchW : Form::PrefetchT0, Width::Bits8,
                 Address{.base = use(function->operands(instruction)[0])});
}

void FastGenerator::generateThreadAddress(Instruction instruction)
{
    const Register reg = newGeneral();
    encoder.loadThreadPointer(reg);
    encoder.addThreadOffset(reg, object::Symbol(function->info(instruction).symbol().index()));
    defineResult(instruction, reg);
}

void FastGenerator::generateAtomicStore(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    // Ordinary stores already keep every order except the total one.
    if (function->info(instruction).ordering != Ordering::SequentiallyConsistent)
    {
        generateStore(instruction);
        return;
    }
    const Type type = typeOf(operands[0]);
    const Address address = addressOf(operands[1]);
    Register reg = Register::None;
    if (storageFor(type).storage == Storage::Float)
    {
        reg = newGeneral();
        copyRegister(reg, use(operands[0]), floatWidth(type));
    }
    else
    {
        reg = takeExtended(operands[0], Unsigned);
    }
    encoder.emitStore(Form::XchgRmReg, memoryWidth(type), address, reg);
}

void FastGenerator::generateAtomicUpdate(Instruction instruction)
{
    using enum CombineKind;
    const auto operands = function->operands(instruction);
    const auto kind = function->info(instruction).detailAs<CombineKind>();
    const Type type = typeOf(operands[1]);
    const bool isFloat = storageFor(type).storage == Storage::Float;
    const unsigned bits = widthOf(operands[1]);
    const Width width = memoryWidth(type);
    const Width size = operationWidth(bits);
    const bool isSigned = kind == MinS || kind == MaxS;
    const bool isOneInstruction =
        kind == Exchange || ((kind == Add || kind == Sub) && nativeWidth(bits).has_value());
    if (!isOneInstruction)
    {
        tracker.reserve(Register::Rax);
    }
    const Address address = addressOf(operands[0]);

    if (isOneInstruction)
    {
        Register reg = Register::None;
        if (isFloat)
        {
            reg = newGeneral();
            copyRegister(reg, use(operands[1]), width);
        }
        else
        {
            reg = takeExtended(operands[1], Unsigned);
        }
        if (kind == Exchange)
        {
            encoder.emitStore(Form::XchgRmReg, width, address, reg);
        }
        else
        {
            if (kind == Sub)
            {
                encoder.emit(Form::Neg, size, reg);
            }
            encoder.emitLocked(Form::XaddRmReg, width, address, reg);
        }
        if (isFloat)
        {
            const Register result = newVector();
            copyRegister(result, reg, width);
            reg = result;
        }
        defineResult(instruction, reg);
        return;
    }

    // Computes the new value from the old one until no other thread interferes.
    const Register old = Register::Rax;
    const Register changed = newGeneral();
    const Register right =
        isFloat ? use(operands[1]) : takeExtended(operands[1], isSigned ? Signed : Unsigned);
    const Register oldFloat = isFloat ? newVector() : Register::None;
    const Register newFloat = isFloat ? newVector() : Register::None;
    const Register oldExtended = isSigned ? newGeneral() : Register::None;
    loadFrom(old, address, Type::integer(bitCount(width)));
    const Label again = encoder.newLabel();
    encoder.bind(again);
    encoder.emitStore(Form::MovRmReg, Width::Bits64, changed, old);
    const auto combine = [&](Form form) { encoder.emit(form, size, changed, right); };
    switch (kind)
    {
    case Add:
        combine(Form::AddRegRm);
        break;
    case Sub:
        combine(Form::SubRegRm);
        break;
    case And:
        combine(Form::AndRegRm);
        break;
    case Nand:
        combine(Form::AndRegRm);
        encoder.emit(Form::Not, size, changed);
        break;
    case Or:
        combine(Form::OrRegRm);
        break;
    case Xor:
        combine(Form::XorRegRm);
        break;
    case MinU:
    case MaxU:
        combine(Form::CmpRegRm);
        encoder.moveIf(kind == MinU ? Condition::Above : Condition::Below, size, changed, right);
        break;
    case MinS:
    case MaxS:
        copyRegister(oldExtended, old, Width::Bits64);
        extend(oldExtended, bits, Signed);
        encoder.emit(Form::CmpRegRm, size, oldExtended, right);
        encoder.moveIf(kind == MinS ? Condition::Greater : Condition::Less, size, changed, right);
        break;
    case FAdd:
    case FSub:
        copyRegister(newFloat, old, width);
        encoder.emit(kind == FAdd ? Form::FloatAdd : Form::FloatSub, width, newFloat, right);
        copyRegister(changed, newFloat, width);
        break;
    case FMin:
    case FMax:
    {
        copyRegister(newFloat, old, width);
        writeFloatMinMax(newFloat, right, width, kind == FMin, false);
        copyRegister(changed, newFloat, width);
        break;
    }
    default:
        break;
    }
    if (!isFloat && !nativeWidth(bits))
    {
        extend(changed, bits, Unsigned);
    }
    encoder.emitLocked(Form::CmpxchgRmReg, width, address, changed);
    encoder.jumpIf(Condition::NotEqual, again);
    if (isFloat)
    {
        copyRegister(oldFloat, old, width);
        defineResult(instruction, oldFloat);
        return;
    }
    defineResult(instruction, old);
}

void FastGenerator::generateCompareExchange(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    takeExtendedInto(Register::Rax, operands[1], Unsigned);
    const Register changed = takeExtended(operands[2], Unsigned);
    const Address address = addressOf(operands[0]);
    encoder.emitLocked(Form::CmpxchgRmReg, memoryWidth(typeOf(operands[1])), address, changed);
    encoder.setIf(Condition::Equal, changed);
    defineResult(instruction, Register::Rax);
    defineResult(instruction, changed, 1);
}

} // namespace blitz::x86
