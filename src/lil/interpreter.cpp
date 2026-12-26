#include "blitz/lil/interpreter.hpp"

#include "blitz/lil/controlFlow.hpp"
#include "blitz/lil/text.hpp"
#include "lil/operandTypes.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace blitz::lil
{

// A function that is ready to run: every operation has a block, and constants have values.
struct Interpreter::Prepared
{
    explicit Prepared(const Function& original) : function(&original)
    {
        if (original.hasFloating())
        {
            copy = std::make_unique<Function>(original);
            placeFloating(*copy);
            function = copy.get();
        }
    }

    const Function* function;
    std::unique_ptr<Function> copy;
    std::vector<RuntimeValue> constants; // Indexed by value.
};

struct Interpreter::Frame
{
    const Prepared* prepared = nullptr;
    Instruction next = {};    // The instruction to run.
    Instruction current = {}; // The one that runs now, or the call that waits for its results.
    std::vector<RuntimeValue> values = {};
    std::vector<Scalar> slots = {};   // Freed when the function returns.
    std::vector<Scalar> dynamic = {}; // Memory from `stack.alloc`.
};

Interpreter::Interpreter(const Module& program, const InterpreterOptions& limits)
    : module(program), options(limits), ownMemory(program.layout(), limits.memoryLimit)
{
    prepared.resize(module.symbolCount());
    hostFunctions.resize(module.symbolCount());
    initializeGlobals();
}

Interpreter::~Interpreter() = default;

void Interpreter::initializeGlobals()
{
    const std::uint32_t pointerBits = module.layout().pointerBits();
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Symbol symbol(index);
        const SymbolInfo& info = module.info(symbol);
        const Global* global = module.global(symbol);
        // Functions have an address but no content that programs could read.
        Result<Scalar> address = ownMemory.allocate(
            global != nullptr ? global->size() : 0, std::max<std::uint64_t>(info.alignment, 16),
            std::format("`@{}`", module.name(symbol)), Region::Static);
        if (!address)
        {
            setupError = address.error().message;
            return;
        }
        if (global == nullptr)
        {
            functionsByAddress.insert(address->bits.toUnsigned().value_or(0), symbol);
        }
        else if (global->isDeclaration && info.linkage == Linkage::Weak)
        {
            address = Scalar{.bits = WideInt::zero(pointerBits)};
        }
        addresses.push_back(*address);
    }
    for (std::size_t index = 0; index < module.symbolCount(); ++index)
    {
        const Global* global = module.global(Symbol(index));
        if (global == nullptr || global->isDeclaration)
        {
            continue;
        }
        const Scalar& start = addresses[index];
        const auto at = [&](std::uint64_t offset)
        {
            return Scalar{.bits = start.bits + WideInt(pointerBits, offset),
                          .origin = start.origin};
        };
        bool isWritten = ownMemory.writeBytes(start, global->bytes).has_value();
        isWritten &= ownMemory
                         .fill(at(global->bytes.size()), Scalar{.bits = WideInt::zero(8)},
                               global->zeroTail, 1)
                         .has_value();
        for (const AddressItem& item : global->addresses)
        {
            Scalar target = addresses[item.symbol.index()];
            target.bits += WideInt::fromSigned(pointerBits, item.addend);
            isWritten &= ownMemory.store(RuntimeValue(Type::pointer(), target), at(item.offset), 1)
                             .has_value();
        }
        check(isWritten, "the content of a global does not fit into its memory");
        if (global->isConst)
        {
            ownMemory.setConst(start);
        }
    }
}

RuntimeValue Interpreter::address(Symbol symbol) const
{
    return {Type::pointer(), addresses[symbol.index()]};
}

void Interpreter::provide(std::string_view name, HostFunction function)
{
    if (const Symbol symbol = module.find(name); symbol.isValid())
    {
        hostFunctions[symbol.index()] = std::move(function);
    }
}

RuntimeValue Interpreter::constantValue(const Function& function, Value value) const
{
    const ValueData& data = function.data(value);
    const Type type = data.type;
    const std::uint32_t width = type.elementBits(function.pointerBits());
    const std::size_t lanes =
        std::size_t{type.laneCount()} * (type.isScalable() ? options.vectorScale : 1);
    RuntimeValue result(type, SmallVector<Scalar, 1>());
    switch (data.kind)
    {
    case ValueKind::Bits:
        result.lanes.push(
            Scalar{.bits = function.constantBits(value).value_or(WideInt::zero(width))});
        break;
    case ValueKind::Address:
        return address(Symbol(data.owner));
    case ValueKind::Vector:
        for (const Value lane : function.constantLanes(value))
        {
            result.lanes.push(constantValue(function, lane).scalar());
        }
        break;
    default:
    {
        const Scalar lane = data.kind == ValueKind::Splat
                                ? constantValue(function, Value(data.owner)).scalar()
                                : Scalar::poison(width);
        for (std::size_t index = 0; index < lanes; ++index)
        {
            result.lanes.push(lane);
        }
        break;
    }
    }
    return result;
}

const Interpreter::Prepared* Interpreter::prepare(Symbol symbol)
{
    std::unique_ptr<Prepared>& entry = prepared[symbol.index()];
    if (entry == nullptr)
    {
        entry = std::make_unique<Prepared>(*module.function(symbol));
        const Function& function = *entry->function;
        entry->constants.resize(function.valueCapacity());
        for (std::size_t index = 0; index < function.valueCapacity(); ++index)
        {
            if (function.isConstant(Value(index)))
            {
                entry->constants[index] = constantValue(function, Value(index));
            }
        }
    }
    return entry.get();
}

Outcome Interpreter::call(Symbol symbol, std::span<const RuntimeValue> arguments)
{
    outcome = {};
    frames.clear();
    if (setupError)
    {
        return {.kind = OutcomeKind::LimitReached, .message = *setupError};
    }
    if (enter(symbol, arguments, false) == Progress::Continue)
    {
        while (step() == Progress::Continue)
        {
        }
    }
    // After a trap or an error some functions are still active.
    while (!frames.empty())
    {
        releaseFrame();
    }
    return std::exchange(outcome, {});
}

// How a run ends

std::string Interpreter::place() const
{
    if (frames.empty() || !frames.back().current.isValid())
    {
        return {};
    }
    const Function& function = *frames.back().prepared->function;
    const Instruction instruction = frames.back().current;
    return std::format("in `@{}`, block `{}`: `{}`: ", module.name(function.symbol()),
                       blockName(function, function.block(instruction)),
                       print(function, instruction));
}

Interpreter::Progress Interpreter::stop(OutcomeKind kind, std::string_view message)
{
    outcome = {.kind = kind, .message = place().append(message)};
    return Progress::Finished;
}

Interpreter::Progress Interpreter::undefined(std::string_view message)
{
    return stop(OutcomeKind::Undefined, message);
}

Interpreter::Progress Interpreter::trap(TrapReason reason)
{
    stop(OutcomeKind::Trapped,
         std::format("traps with `{}`",
                     detailNames(DetailKind::TrapReason)[static_cast<std::size_t>(reason)]));
    outcome.reason = reason;
    return Progress::Finished;
}

Interpreter::Progress Interpreter::finish(const Result<void>& result)
{
    return result ? Progress::Continue : undefined(result.error().message);
}

// Values

const RuntimeValue& Interpreter::operand(Value value) const
{
    const Frame& frame = frames.back();
    const Prepared& code = *frame.prepared;
    return code.function->isConstant(value) ? code.constants[value.index()]
                                            : frame.values[value.index()];
}

const RuntimeValue& Interpreter::operand(Instruction instruction, std::size_t index) const
{
    return operand(frames.back().prepared->function->operands(instruction)[index]);
}

Interpreter::Progress Interpreter::setResult(Instruction instruction, Result<RuntimeValue> value)
{
    if (!value)
    {
        return undefined(value.error().message);
    }
    Frame& frame = frames.back();
    frame.values[frame.prepared->function->result(instruction).index()] = std::move(*value);
    return Progress::Continue;
}

// Running instructions

Interpreter::Progress Interpreter::step()
{
    Frame& frame = frames.back();
    const Function& function = *frame.prepared->function;
    frame.current = frame.next;
    if (++steps > options.stepLimit)
    {
        return stop(OutcomeKind::LimitReached, "the program runs longer than the limit allows");
    }
    frame.next = function.next(frame.current);
    return canEvaluate(function.opcode(frame.current)) ? executePure(frame.current)
                                                       : execute(frame.current);
}

Interpreter::Progress Interpreter::executePure(Instruction instruction)
{
    Frame& frame = frames.back();
    const Function& function = *frame.prepared->function;
    std::array<const RuntimeValue*, 3> list{};
    const std::span<const Value> operands = function.operands(instruction);
    for (std::size_t index = 0; index < operands.size(); ++index)
    {
        list[index] = &operand(operands[index]);
    }
    SmallVector<RuntimeValue, 2> results;
    const Evaluation evaluation =
        evaluate(function, instruction, std::span(list).first(operands.size()), options.vectorScale,
                 results);
    if (evaluation.status == EvaluationStatus::Trapped)
    {
        return trap(evaluation.reason);
    }
    if (evaluation.status == EvaluationStatus::Undefined)
    {
        return undefined(evaluation.message);
    }
    if (function.info(instruction).flags.has(Flag::Inbounds))
    {
        for (Scalar& lane : results[0].lanes)
        {
            if (!lane.isPoison && !ownMemory.isInbounds(lane))
            {
                lane = Scalar::poison(lane.bits.width());
            }
        }
    }
    const ValueRange values = function.results(instruction);
    for (std::size_t index = 0; index < values.size(); ++index)
    {
        frame.values[values[index].index()] = std::move(results[index]);
    }
    return Progress::Continue;
}

Interpreter::Progress Interpreter::execute(Instruction instruction)
{
    const Function& function = *frames.back().prepared->function;
    const InstructionInfo& info = function.info(instruction);
    using enum Opcode;
    switch (info.opcode)
    {
    case Load:
    case Store:
    case MemCopy:
    case MemMove:
    case MemFill:
        return executeMemory(instruction);
    case LoadMasked:
    case StoreMasked:
    case LoadGather:
    case StoreScatter:
        return executeMasked(instruction);
    case AtomicLoad:
    case AtomicStore:
    case AtomicRmw:
    case AtomicCas:
        return executeAtomic(instruction);
    case StackAlloc:
    case StackSave:
    case StackRestore:
    case LifetimeStart:
    case LifetimeEnd:
        return executeStack(instruction);
    case Prefetch:
    case PrefetchWrite:
    case Fence: // Only one thread runs, so every access is in order already.
        return Progress::Continue;
    case PtrExpose:
    {
        RuntimeValue result = operand(instruction, 0);
        result.type = info.type;
        for (Scalar& lane : result.lanes)
        {
            if (!lane.isPoison)
            {
                ownMemory.expose(lane);
            }
            lane.origin = NoOrigin;
        }
        return setResult(instruction, std::move(result));
    }
    case TlsAddr:
        return setResult(instruction, address(info.symbol()));
    case Assume:
        if (const Scalar& condition = operand(instruction, 0).scalar();
            condition.isPoison || condition.bits.isZero())
        {
            return undefined("the assumption does not hold");
        }
        return Progress::Continue;
    case Call:
    case CallIndirect:
    case TailCall:
    case TailCallIndirect:
    case Invoke:
    case InvokeIndirect:
        return executeCall(instruction);
    case Jump:
        return jump(instruction, 0);
    case Branch:
    {
        const Scalar& condition = operand(instruction, 0).scalar();
        return condition.isPoison ? undefined("branches on poison")
                                  : jump(instruction, condition.bits.isZero() ? 1 : 0);
    }
    case Switch:
    {
        const Scalar& value = operand(instruction, 0).scalar();
        if (value.isPoison)
        {
            return undefined("switches on poison");
        }
        const std::span<const BlockTarget> targets = function.targets(instruction);
        std::size_t chosen = 0;
        for (std::size_t index = 1; index < targets.size() && chosen == 0; ++index)
        {
            chosen = operand(targets[index].caseValue).scalar().bits == value.bits ? index : 0;
        }
        return jump(instruction, chosen);
    }
    case Return:
    {
        SmallVector<RuntimeValue, 2> values;
        for (const Value value : function.operands(instruction))
        {
            values.push(operand(value));
        }
        return leave(std::move(values));
    }
    case Unwind:
        return unwind(operand(instruction, 0));
    case Trap:
        return trap(info.detailAs<TrapReason>());
    case Unreachable:
        return undefined("this code must never run");
    default:
        return stop(OutcomeKind::Unsupported, "the interpreter does not know this operation");
    }
}

Interpreter::Progress Interpreter::executeMemory(Instruction instruction)
{
    const InstructionInfo& info = frames.back().prepared->function->info(instruction);
    const std::uint64_t alignment = info.alignment();
    const Scalar& first = operand(instruction, 0).scalar();
    if (info.opcode == Opcode::Load)
    {
        return setResult(instruction,
                         ownMemory.load(info.type, first, alignment, options.vectorScale,
                                        info.flags.has(Flag::Frozen)));
    }
    const Scalar& second = operand(instruction, 1).scalar();
    if (info.opcode == Opcode::Store)
    {
        return finish(ownMemory.store(operand(instruction, 0), second, alignment));
    }
    const Scalar& size = operand(instruction, 2).scalar();
    if (size.isPoison)
    {
        return undefined("the size is poison");
    }
    const std::uint64_t count = size.bits.toUnsigned().value_or(0);
    return finish(info.opcode == Opcode::MemFill ? ownMemory.fill(first, second, count, alignment)
                                                 : ownMemory.move(first, second, count, alignment,
                                                                  info.opcode == Opcode::MemMove));
}

// Masked and gathered accesses, which treat each lane as an access of its own.
Interpreter::Progress Interpreter::executeMasked(Instruction instruction)
{
    const InstructionInfo& info = frames.back().prepared->function->info(instruction);
    const bool isLoad = info.opcode == Opcode::LoadMasked || info.opcode == Opcode::LoadGather;
    const bool isGathered =
        info.opcode == Opcode::LoadGather || info.opcode == Opcode::StoreScatter;
    const RuntimeValue& pointers = operand(instruction, isLoad ? 0 : 1);
    const RuntimeValue& mask = operand(instruction, isLoad ? 1 : 2);
    RuntimeValue value = operand(instruction, isLoad ? 2 : 0);
    const Type element = info.type.element();
    const std::uint32_t bits = element.elementBits(module.layout().pointerBits());
    const std::uint32_t pointerBits = module.layout().pointerBits();
    for (std::size_t lane = 0; lane < value.lanes.size(); ++lane)
    {
        if (mask.lanes[lane].isPoison)
        {
            return undefined("the mask is poison");
        }
        if (mask.lanes[lane].bits.isZero())
        {
            continue;
        }
        Scalar pointer = pointers.lanes[isGathered ? lane : 0];
        // Only the first lane of a masked access has the full alignment. The lanes are packed.
        std::uint64_t alignment = info.alignment();
        if (!isGathered)
        {
            const std::uint64_t offset = lane * std::uint64_t{bits / 8};
            pointer.bits += WideInt(pointerBits, offset);
            alignment = offset == 0 ? alignment : std::min(alignment, offset & (0 - offset));
        }
        const Type laneType = Type::vector(element, 1);
        if (isLoad)
        {
            Result<RuntimeValue> loaded = ownMemory.load(laneType, pointer, alignment);
            if (!loaded)
            {
                return undefined(loaded.error().message);
            }
            value.lanes[lane] = std::move(loaded->lanes[0]);
        }
        else if (const Result<void> stored =
                     ownMemory.store(RuntimeValue(laneType, value.lanes[lane]), pointer, alignment);
                 !stored)
        {
            return undefined(stored.error().message);
        }
    }
    return isLoad ? setResult(instruction, std::move(value)) : Progress::Continue;
}

Interpreter::Progress Interpreter::executeAtomic(Instruction instruction)
{
    const Function& function = *frames.back().prepared->function;
    const InstructionInfo& info = function.info(instruction);
    const std::uint64_t alignment = accessSize(info.type, module.layout());
    if (info.opcode == Opcode::AtomicStore)
    {
        return finish(
            ownMemory.store(operand(instruction, 0), operand(instruction, 1).scalar(), alignment));
    }
    const Scalar& pointer = operand(instruction, 0).scalar();
    Result<RuntimeValue> old = ownMemory.load(info.type, pointer, alignment);
    if (info.opcode == Opcode::AtomicLoad || !old)
    {
        return setResult(instruction, std::move(old));
    }
    if (info.opcode == Opcode::AtomicRmw)
    {
        const Scalar combined = combine(info.detailAs<CombineKind>(), info.type, old->scalar(),
                                        operand(instruction, 1).scalar());
        const Result<void> stored =
            ownMemory.store(RuntimeValue(info.type, combined), pointer, alignment);
        return stored ? setResult(instruction, std::move(old)) : undefined(stored.error().message);
    }
    const Scalar& expected = operand(instruction, 1).scalar();
    if (expected.isPoison || old->scalar().isPoison)
    {
        return undefined("poison decides whether the operation writes");
    }
    const bool isEqual = expected.bits == old->scalar().bits;
    if (isEqual)
    {
        if (const Result<void> stored =
                ownMemory.store(operand(instruction, 2), pointer, alignment);
            !stored)
        {
            return undefined(stored.error().message);
        }
    }
    frames.back().values[function.results(instruction)[1].index()] =
        RuntimeValue(Type::boolean(), Scalar{.bits = WideInt(1, isEqual ? 1 : 0)});
    return setResult(instruction, std::move(old));
}

Interpreter::Progress Interpreter::executeStack(Instruction instruction)
{
    Frame& frame = frames.back();
    const InstructionInfo& info = frame.prepared->function->info(instruction);
    if (info.opcode == Opcode::StackSave)
    {
        // The value only counts allocations. Programs may do nothing else with it.
        const WideInt count(module.layout().pointerBits(), frame.dynamic.size());
        return setResult(instruction, RuntimeValue(Type::pointer(), Scalar{.bits = count}));
    }
    const Scalar& first = operand(instruction, 0).scalar();
    if (first.isPoison)
    {
        return undefined("the operand is poison");
    }
    if (info.opcode == Opcode::StackAlloc)
    {
        const Result<Scalar> memory =
            ownMemory.allocate(first.bits.toUnsigned().value_or(0), info.alignment(),
                               "memory from `stack.alloc`", Region::Stack);
        if (!memory)
        {
            return stop(OutcomeKind::LimitReached, memory.error().message);
        }
        frame.dynamic.push_back(*memory);
        return setResult(instruction, RuntimeValue(Type::pointer(), *memory));
    }
    if (info.opcode == Opcode::StackRestore)
    {
        const std::uint64_t count = first.bits.toUnsigned().value_or(0);
        if (first.origin != NoOrigin || count > frame.dynamic.size())
        {
            return undefined("the operand does not come from a matching `stack.save`");
        }
        while (frame.dynamic.size() > count)
        {
            ownMemory.release(frame.dynamic.back());
            frame.dynamic.pop_back();
        }
        return Progress::Continue;
    }
    ownMemory.setLive(first, info.opcode == Opcode::LifetimeStart);
    return Progress::Continue;
}

// Control flow

// Continues in a target of the instruction. `provided` comes before the written arguments.
Interpreter::Progress Interpreter::jump(Instruction instruction, std::size_t target,
                                        std::span<const RuntimeValue> provided)
{
    Frame& frame = frames.back();
    const Function& function = *frame.prepared->function;
    const Block block = function.targets(instruction)[target].block;
    // Arguments may be parameters of the same block, so all are read before any is written.
    SmallVector<RuntimeValue, 4> arguments(provided);
    for (const Value argument : function.targetArguments(instruction, target))
    {
        arguments.push(operand(argument));
    }
    const std::span<const Value> parameters = function.parameters(block);
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        frame.values[parameters[index].index()] = std::move(arguments[index]);
    }
    frame.next = function.firstInstruction(block);
    return Progress::Continue;
}

Interpreter::Progress Interpreter::executeCall(Instruction instruction)
{
    const Function& function = *frames.back().prepared->function;
    const InstructionInfo& info = function.info(instruction);
    std::span<const Value> operands = function.operands(instruction);
    for (const BlockTarget& target : function.targets(instruction))
    {
        operands = operands.first(operands.size() - target.argumentCount);
    }
    Symbol callee;
    if (isIndirectCall(info.opcode))
    {
        const Scalar& pointer = operand(operands[0]).scalar();
        operands = operands.subspan(1);
        if (pointer.isPoison)
        {
            return undefined("calls through poison");
        }
        const Symbol* found = functionsByAddress.find(pointer.bits.toUnsigned().value_or(0));
        if (found == nullptr)
        {
            return undefined("the pointer to call is not the address of a function");
        }
        callee = *found;
        if (module.function(callee)->signature() != function.signature(info.signature()))
        {
            return undefined(std::format("`@{}` has another signature", module.name(callee)));
        }
    }
    else
    {
        callee = info.symbol();
    }
    SmallVector<RuntimeValue, 4> arguments;
    for (const Value value : operands)
    {
        arguments.push(operand(value));
    }
    return enter(callee, arguments,
                 info.opcode == Opcode::TailCall || info.opcode == Opcode::TailCallIndirect);
}

// Starts a function. A tail call removes the calling function first.
Interpreter::Progress Interpreter::enter(Symbol symbol, std::span<const RuntimeValue> arguments,
                                         bool replacesFrame)
{
    const Function* function = module.function(symbol);
    if (function == nullptr)
    {
        return stop(OutcomeKind::Unsupported, "only functions can be called");
    }
    const Signature& signature = function->signature();
    const std::size_t wanted = signature.parameters.size();
    bool fits = signature.isVariadic ? arguments.size() >= wanted : arguments.size() == wanted;
    for (std::size_t index = 0; fits && index < wanted; ++index)
    {
        fits = arguments[index].type == signature.parameters[index].type;
    }
    if (!fits)
    {
        return stop(OutcomeKind::Unsupported,
                    std::format("the arguments do not fit `@{}`", module.name(symbol)));
    }
    if (function->isDeclaration())
    {
        return callHost(*function, arguments, replacesFrame);
    }
    if (frames.size() >= options.callDepthLimit)
    {
        return stop(OutcomeKind::LimitReached, "too many calls are active at the same time");
    }

    Frame frame{.prepared = prepare(symbol)};
    const Function& code = *frame.prepared->function;
    frame.values.resize(code.valueCapacity());
    frame.next = code.firstInstruction(code.entry());
    const auto allocate = [&](std::uint64_t size, std::uint64_t alignment, std::string label)
    {
        const Result<Scalar> memory =
            ownMemory.allocate(size, alignment, std::move(label), Region::Stack);
        if (memory)
        {
            frame.slots.push_back(*memory);
        }
        return memory;
    };
    std::optional<std::string> problem;
    for (std::size_t index = 0; index < wanted && !problem; ++index)
    {
        const Parameter& parameter = signature.parameters[index];
        RuntimeValue value = arguments[index];
        if (parameter.nonNull && value.scalar().bits.isZero())
        {
            value.lanes[0].isPoison = true;
        }
        if (parameter.pass == PassKind::ByValue)
        {
            // The function gets its own copy of the struct.
            const Result<Scalar> copy =
                allocate(parameter.size, parameter.alignment, "a struct passed by value");
            const Result<void> copied =
                copy ? ownMemory.move(*copy, value.scalar(), parameter.size, 1, true)
                     : std::unexpected(copy.error());
            if (!copied)
            {
                problem = copied.error().message;
                break;
            }
            value = RuntimeValue(Type::pointer(), *copy);
        }
        frame.values[code.parameters()[index].index()] = std::move(value);
    }
    if (problem)
    {
        return undefined(*problem);
    }
    for (const SlotData& slot : code.slots())
    {
        const std::string_view name = code.name(slot.address);
        const Result<Scalar> memory = allocate(
            slot.size, slot.alignment, name.empty() ? "a stack slot" : std::format("`%{}`", name));
        if (!memory)
        {
            return stop(OutcomeKind::LimitReached, memory.error().message);
        }
        frame.values[slot.address.index()] = RuntimeValue(Type::pointer(), *memory);
    }
    if (replacesFrame)
    {
        releaseFrame();
    }
    frames.push_back(std::move(frame));
    return Progress::Continue;
}

Interpreter::Progress Interpreter::callHost(const Function& function,
                                            std::span<const RuntimeValue> arguments,
                                            bool replacesFrame)
{
    const HostFunction& host = hostFunctions[function.symbol().index()];
    const std::string_view name = module.name(function.symbol());
    if (!host)
    {
        return stop(OutcomeKind::Unsupported,
                    std::format("`@{}` is defined outside of this module", name));
    }
    HostResult result = host(*this, arguments);
    if (result.undefined)
    {
        return undefined(*result.undefined);
    }
    if (result.trap)
    {
        return trap(*result.trap);
    }
    if (result.exception)
    {
        if (function.signature().neverUnwinds)
        {
            return undefined(std::format("`@{}` unwinds although it is `nounwind`", name));
        }
        if (replacesFrame)
        {
            releaseFrame();
        }
        return unwindCaller(std::move(*result.exception));
    }
    const std::span<const Type> expected = function.signature().results;
    if (function.signature().neverReturns ||
        !std::ranges::equal(result.values, expected, {}, &RuntimeValue::type))
    {
        return undefined(std::format("`@{}` does not return what its signature says", name));
    }
    return replacesFrame ? leave(std::move(result.values)) : finishCall(std::move(result.values));
}

void Interpreter::releaseFrame()
{
    const Frame& frame = frames.back();
    for (const std::vector<Scalar>* list : {&frame.slots, &frame.dynamic})
    {
        for (const Scalar& memory : *list)
        {
            ownMemory.release(memory);
        }
    }
    frames.pop_back();
}

// Returns from the current function.
Interpreter::Progress Interpreter::leave(SmallVector<RuntimeValue, 2> values)
{
    releaseFrame();
    return finishCall(std::move(values));
}

// Gives the results to the call that waits in the current frame.
Interpreter::Progress Interpreter::finishCall(SmallVector<RuntimeValue, 2> values)
{
    if (frames.empty())
    {
        outcome = {.kind = OutcomeKind::Returned, .values = std::move(values)};
        return Progress::Finished;
    }
    Frame& frame = frames.back();
    const Function& function = *frame.prepared->function;
    if (isInvoke(function.opcode(frame.current)))
    {
        return jump(frame.current, 0, values);
    }
    const ValueRange results = function.results(frame.current);
    for (std::size_t index = 0; index < results.size(); ++index)
    {
        frame.values[results[index].index()] = std::move(values[index]);
    }
    return Progress::Continue;
}

// Leaves the current function with an exception.
Interpreter::Progress Interpreter::unwind(RuntimeValue exception)
{
    if (frames.back().prepared->function->signature().neverUnwinds)
    {
        return trap(TrapReason::Unwind);
    }
    releaseFrame();
    return unwindCaller(std::move(exception));
}

// Finds the closest `invoke` for an exception that left a called function.
Interpreter::Progress Interpreter::unwindCaller(RuntimeValue exception)
{
    while (!frames.empty())
    {
        const Frame& frame = frames.back();
        const Function& function = *frame.prepared->function;
        if (isInvoke(function.opcode(frame.current)))
        {
            return jump(frame.current, 1, {&exception, 1});
        }
        if (function.signature().neverUnwinds)
        {
            return trap(TrapReason::Unwind);
        }
        releaseFrame();
    }
    outcome = {.kind = OutcomeKind::Unwound,
               .values = {std::move(exception)},
               .message = "an exception left the program"};
    return Progress::Finished;
}

} // namespace blitz::lil
