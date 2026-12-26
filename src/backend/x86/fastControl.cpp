#include "backend/x86/fastGenerator.hpp"

#include <algorithm>
#include <format>

// Calls and control flow in the fast generator.
namespace blitz::x86
{

using lil::PassKind;
using lil::TrapReason;
using lil::ValueKind;
using enum Signedness;

namespace
{

constexpr std::uint32_t AllRegisters = 0xffffffff;
constexpr std::uint32_t ChangedByCalls = ~TrackedMachine::preserved;

Signedness signednessOf(lil::Extension extension)
{
    return extension == lil::Extension::Sign ? Signed : Unsigned;
}

} // namespace

// Moves values into certain registers, all at the same time as far as the program can tell.
// Afterwards the registers in `lost` belong to no value.
void FastGenerator::loadRegisters(std::span<const Register> targets, std::span<const Value> values,
                                  std::uint32_t lost)
{
    struct Move
    {
        Register to;
        Register from;
    };

    SmallVector<Move, 16> moves;
    SmallVector<std::size_t, 16> others;
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        const ValueKind kind = function->data(values[index]).kind;
        const bool isTracked = kind == ValueKind::Result || kind == ValueKind::Parameter;
        const Register from = isTracked ? tracker.registerOf(values[index]) : Register::None;
        if (from == Register::None)
        {
            others.push(index);
        }
        else if (from != targets[index])
        {
            moves.push({targets[index], from});
        }
    }
    while (!moves.empty())
    {
        // Prefers a register that no other move still reads.
        const auto isFree = [&](const Move& move)
        {
            return std::ranges::none_of(moves,
                                        [&](const Move& other) { return other.from == move.to; });
        };
        Move* ready = std::ranges::find_if(moves, isFree);
        if (ready != moves.end())
        {
            copyRegister(ready->to, ready->from, Width::Bits64);
        }
        else
        {
            // Only cycles are left. An exchange completes one move and shortens the cycle.
            ready = moves.begin();
            const Move move = *ready;
            if (isVector(move.to))
            {
                encoder.emit(Form::Xorps, Width::Bits32, move.to, move.from);
                encoder.emit(Form::Xorps, Width::Bits32, move.from, move.to);
                encoder.emit(Form::Xorps, Width::Bits32, move.to, move.from);
            }
            else
            {
                encoder.emitStore(Form::XchgRmReg, Width::Bits64, move.to, move.from);
            }
            for (Move& other : moves)
            {
                if (&other != ready && other.from == move.to)
                {
                    other.from = move.from;
                }
                else if (&other != ready && other.from == move.from)
                {
                    other.from = move.to;
                }
            }
        }
        *ready = moves.back();
        (void)moves.pop();
        // An exchange can leave a value where it belongs.
        for (std::size_t index = moves.size(); index-- > 0;)
        {
            if (moves[index].from == moves[index].to)
            {
                moves[index] = moves.back();
                (void)moves.pop();
            }
        }
    }
    tracker.forgetRegisters(lost);
    for (const Register target : targets)
    {
        tracker.pin(target);
    }
    for (const std::size_t index : others)
    {
        takeInto(targets[index], values[index]);
    }
}

// Brings all arguments to where the callee expects them. The stack has room already, starting
// at the stack pointer.
void FastGenerator::loadArguments(const lil::Signature& signature, const CallLayout& layout,
                                  std::span<const Value> arguments, std::optional<Value> callee)
{
    const auto extensionOf = [&](std::size_t index)
    {
        return index < signature.parameters.size() ? signature.parameters[index].extension
                                                   : lil::Extension::None;
    };
    SmallVector<Register, 16> targets;
    SmallVector<Value, 16> values;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        const Place& place = layout.parameters[index];
        if (!place.isInMemory())
        {
            targets.push(place.reg);
            values.push(arguments[index]);
            continue;
        }
        const std::uint32_t pins = tracker.pins();
        const Address target{.base = Register::Rsp,
                             .displacement = static_cast<std::int32_t>(place.stackOffset)};
        if (index < signature.parameters.size() &&
            signature.parameters[index].pass == PassKind::ByValue)
        {
            copyStruct(target, arguments[index], signature.parameters[index].size);
        }
        else if (storageFor(typeOf(arguments[index])).size == 16)
        {
            storeValue(target, arguments[index]);
        }
        else
        {
            const lil::Extension extension = extensionOf(index);
            const Register reg = extension == lil::Extension::None
                                     ? use(arguments[index])
                                     : takeExtended(arguments[index], signednessOf(extension));
            encoder.emitStore(isVector(reg) ? Form::FloatStore : Form::MovRmReg, Width::Bits64,
                              target, reg);
        }
        tracker.restorePins(pins);
    }
    if (callee)
    {
        targets.push(Register::R11);
        values.push(*callee);
    }
    tracker.storeForCall(ChangedByCalls);
    loadRegisters(targets, values, ChangedByCalls);
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        const lil::Extension extension = extensionOf(index);
        if (extension != lil::Extension::None && !layout.parameters[index].isInMemory())
        {
            extend(layout.parameters[index].reg, widthOf(arguments[index]),
                   signednessOf(extension));
        }
    }
    if (signature.isVariadic)
    {
        // The callee wants to know how many vector registers hold arguments.
        encoder.loadConstant(Register::Rax, layout.vectorCount);
    }
}

// Copies a struct onto the stack. The source cannot overlap it.
void FastGenerator::copyStruct(const Address& target, Value source, std::uint64_t size)
{
    const Address from{.base = use(source)};
    if (size <= 128)
    {
        copyBytes(target, from, size, false);
        return;
    }
    const Register position = newGeneral();
    const Register word = newGeneral();
    const std::uint64_t whole = size / 8 * 8;
    encoder.loadConstant(position, 0 - whole);
    const auto end = static_cast<std::int32_t>(whole);
    const Label again = encoder.newLabel();
    encoder.bind(again);
    Address place = from.plus(end);
    place.index = position;
    encoder.emit(Form::MovRegRm, Width::Bits64, word, place);
    place = target.plus(end);
    place.index = position;
    encoder.emitStore(Form::MovRmReg, Width::Bits64, place, word);
    encoder.emitImmediate(Form::AddRmImm, Width::Bits64, position, 8);
    encoder.jumpIf(Condition::NotEqual, again);
    copyBytes(target.plus(end), from.plus(end), size - whole, false);
}

bool FastGenerator::checkCall(const lil::Signature& signature, const CallLayout& layout)
{
    if (signature.convention == lil::CallingConvention::Win64)
    {
        unsupported("the convention `win64`");
        return false;
    }
    if (layout.hasTooManyResults)
    {
        unsupported("more than 9 general or 16 float results");
        return false;
    }
    return true;
}

void FastGenerator::generateCall(Instruction instruction)
{
    const bool isIndirect = function->opcode(instruction) == Opcode::CallIndirect;
    const lil::Signature& signature = function->calleeSignature(instruction);
    auto arguments = function->operands(instruction);
    std::optional<Value> callee;
    if (isIndirect)
    {
        callee = arguments[0];
        arguments = arguments.subspan(1);
    }
    SmallVector<Type, 8> extraTypes;
    for (std::size_t index = signature.parameters.size(); index < arguments.size(); ++index)
    {
        extraTypes.push(typeOf(arguments[index]));
    }
    const CallLayout layout = layoutCall(signature, extraTypes);
    if (!checkCall(signature, layout))
    {
        return;
    }
    if (layout.stackSize != 0)
    {
        encoder.emitImmediate(Form::SubRmImm, Width::Bits64, Register::Rsp, layout.stackSize);
    }
    loadArguments(signature, layout, arguments, callee);
    if (isIndirect)
    {
        encoder.emit(Form::CallRm, Width::Bits64, Register::R11);
    }
    else
    {
        encoder.call(object::Symbol(function->info(instruction).symbol().index()));
    }
    if (layout.stackSize != 0)
    {
        encoder.emitImmediate(Form::AddRmImm, Width::Bits64, Register::Rsp, layout.stackSize);
    }
    for (std::size_t index = 0; index < layout.results.size(); ++index)
    {
        const Value result = function->results(instruction)[index];
        if (!layout.results[index].isX87)
        {
            defineResult(instruction, layout.results[index].reg, index);
        }
        else if (plan.useCount(result) == 0)
        {
            encoder.emit(Form::X87Pop);
        }
        else
        {
            const std::int32_t slot = tracker.defineInSlot(result, storageFor(typeOf(result)));
            encoder.emit(Form::X87StoreExtended, Width::Bits32,
                         Address{.base = Register::Rbp, .displacement = slot});
        }
    }
}

// Replaces the current function. The registers are restored after the end of the function's
// own code, because only then it is clear which ones it uses.
void FastGenerator::generateTailCall(Instruction instruction)
{
    const bool isIndirect = function->opcode(instruction) == Opcode::TailCallIndirect;
    const lil::Signature& signature = function->calleeSignature(instruction);
    auto arguments = function->operands(instruction);
    std::optional<Value> callee;
    if (isIndirect)
    {
        callee = arguments[0];
        arguments = arguments.subspan(1);
    }
    const CallLayout layout = layoutCall(signature);
    if (!checkCall(signature, layout))
    {
        return;
    }
    if (layout.stackSize > ownLayout.stackSize || signature.isVariadic)
    {
        unsupported("a tail call that needs more stack arguments than its function got");
        return;
    }
    // The arguments in memory take the place of the function's own ones, which may still be
    // needed. So all of them are read first.
    SmallVector<std::uint32_t, 8> pushed;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        if (!layout.parameters[index].isInMemory())
        {
            continue;
        }
        if (signature.parameters[index].pass == PassKind::ByValue)
        {
            unsupported("a tail call that passes a struct by value");
            return;
        }
        if (storageFor(typeOf(arguments[index])).size == 16)
        {
            unsupported(std::format("a tail call that passes `{}` on the stack",
                                    typeOf(arguments[index]).toString()));
            return;
        }
        const std::uint32_t pins = tracker.pins();
        const lil::Extension extension = signature.parameters[index].extension;
        Register reg = extension == lil::Extension::None
                           ? use(arguments[index])
                           : takeExtended(arguments[index], signednessOf(extension));
        if (isVector(reg))
        {
            const Register general = newGeneral();
            copyRegister(general, reg, Width::Bits64);
            reg = general;
        }
        encoder.emit(Form::Push, Width::Bits64, reg);
        pushed.push(layout.parameters[index].stackOffset);
        tracker.restorePins(pins);
    }
    // The other arguments leave that memory before it changes.
    const std::uint32_t pins = tracker.pins();
    if (!pushed.empty())
    {
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const ValueKind kind = function->data(arguments[index]).kind;
            if (!layout.parameters[index].isInMemory() &&
                (kind == ValueKind::Parameter || kind == ValueKind::Result))
            {
                (void)use(arguments[index]);
            }
        }
        if (callee)
        {
            (void)use(*callee);
        }
    }
    for (std::size_t index = pushed.size(); index-- > 0;)
    {
        encoder.emit(Form::PopRm, Width::Bits64,
                     Address{.base = Register::Rbp,
                             .displacement = static_cast<std::int32_t>(16 + pushed[index])});
    }
    tracker.restorePins(pins);
    SmallVector<Register, 16> targets;
    SmallVector<Value, 16> values;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        if (!layout.parameters[index].isInMemory())
        {
            targets.push(layout.parameters[index].reg);
            values.push(arguments[index]);
        }
    }
    if (callee)
    {
        targets.push(Register::R11);
        values.push(*callee);
    }
    loadRegisters(targets, values, AllRegisters);
    const Label exit = encoder.newLabel();
    tailExits.push({exit, isIndirect
                              ? object::Symbol()
                              : object::Symbol(function->info(instruction).symbol().index())});
    encoder.jump(exit);
}

void FastGenerator::generateReturn(Instruction instruction)
{
    const auto operands = function->operands(instruction);
    if (ownLayout.results.size() == operands.size())
    {
        SmallVector<Register, 8> targets;
        SmallVector<Value, 8> values;
        for (std::size_t index = 0; index < operands.size(); ++index)
        {
            if (!ownLayout.results[index].isX87)
            {
                targets.push(ownLayout.results[index].reg);
                values.push(operands[index]);
                continue;
            }
            encoder.emit(
                Form::X87LoadExtended, Width::Bits32,
                Address{.base = Register::Rbp, .displacement = tracker.store(operands[index])});
        }
        loadRegisters(targets, values, AllRegisters);
    }
    if (structReturnSlot != 0 && operands.empty())
    {
        encoder.emit(Form::MovRegRm, Width::Bits64, Register::Rax,
                     Address{.base = Register::Rbp, .displacement = structReturnSlot});
    }
    usesExit = true;
    if (currentPosition + 1 != plan.order().size())
    {
        encoder.jump(exitLabel);
    }
}

void FastGenerator::generateTrap(TrapReason reason)
{
    // An instruction that is never valid. Its unused operand tells the reason.
    encoder.emit(
        Form::Ud1, Width::Bits32, Register::Rax,
        Address{.base = Register::Rax, .displacement = static_cast<std::int32_t>(reason) + 1});
}

bool FastGenerator::needsArguments(Instruction instruction, std::size_t target) const
{
    const auto parameters = function->parameters(function->targets(instruction)[target].block);
    const auto arguments = function->targetArguments(instruction, target);
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (parameters[index] != arguments[index] && plan.useCount(parameters[index]) != 0)
        {
            return true;
        }
    }
    return false;
}

void FastGenerator::writeTargetArguments(Instruction instruction, std::size_t target)
{
    const lil::Block block = function->targets(instruction)[target].block;
    const auto parameters = function->parameters(block);
    const auto arguments = function->targetArguments(instruction, target);
    const auto slotAt = [](std::int32_t offset)
    { return Address{.base = Register::Rbp, .displacement = offset}; };
    const auto isUnused = [&](std::size_t index)
    { return parameters[index] == arguments[index] || plan.useCount(parameters[index]) == 0; };
    // A jump back can give a parameter the old value of another one. These are read first, so
    // that no write comes before a read.
    const auto readsParameter = [&](std::size_t index)
    {
        return function->data(arguments[index]).kind == ValueKind::Parameter &&
               tracker.registerOf(arguments[index]) == Register::None &&
               std::ranges::find(parameters, arguments[index]) != parameters.end();
    };
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (!isUnused(index) && readsParameter(index))
        {
            encoder.emit(Form::PushRm, Width::Bits64, slotAt(tracker.slotOf(arguments[index])));
        }
    }
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (isUnused(index))
        {
            continue;
        }
        const StorageInfo info = storageFor(typeOf(parameters[index]));
        const Address slot = slotAt(tracker.defineInSlot(parameters[index], info));
        if (readsParameter(index))
        {
            continue;
        }
        const Value argument = arguments[index];
        const ValueKind kind = function->data(argument).kind;
        const Width width = info.size == 4 ? Width::Bits32 : Width::Bits64;
        Register source = moveScratch;
        if (kind == ValueKind::Result || kind == ValueKind::Parameter)
        {
            source = tracker.registerOf(argument);
            if (source == Register::None)
            {
                source = moveScratch;
                encoder.emit(Form::MovRegRm, width, source, slotAt(tracker.slotOf(argument)));
            }
        }
        else if (kind == ValueKind::Address || kind == ValueKind::Slot)
        {
            loadAddress(source, argument);
        }
        else
        {
            const std::uint64_t bits = function->constantWord(argument).value_or(0);
            const auto number = static_cast<std::int64_t>(bits);
            if (width == Width::Bits32 || number == static_cast<std::int32_t>(number))
            {
                encoder.emitImmediate(Form::MovRmImm, width, slot, number);
                continue;
            }
            encoder.loadConstant(source, bits);
        }
        encoder.emitStore(isVector(source) ? Form::FloatStore : Form::MovRmReg, width, slot,
                          source);
    }
    for (std::size_t index = parameters.size(); index-- > 0;)
    {
        if (!isUnused(index) && readsParameter(index))
        {
            encoder.emit(Form::PopRm, Width::Bits64, slotAt(tracker.slotOf(parameters[index])));
        }
    }
}

void FastGenerator::jumpToBlock(lil::Block block)
{
    encoder.jump(blockLabels[plan.position(block)]);
}

void FastGenerator::generateBranch(Instruction instruction)
{
    const auto targets = function->targets(instruction);
    const auto isNext = [&](std::size_t index)
    { return plan.position(targets[index].block) == currentPosition + 1; };
    const auto labelOf = [&](std::size_t index)
    { return blockLabels[plan.position(targets[index].block)]; };
    // Leaves the block, after everything that needs the flags.
    const auto leaveTo = [&](std::size_t index)
    {
        writeTargetArguments(instruction, index);
        if (!isNext(index))
        {
            jumpToBlock(targets[index].block);
        }
    };
    if (function->opcode(instruction) == Opcode::Jump)
    {
        moveScratch = needsArguments(instruction, 0) ? newGeneral() : Register::None;
        leaveTo(0);
        return;
    }
    const bool hasArguments[] = {needsArguments(instruction, 0), needsArguments(instruction, 1)};
    moveScratch = hasArguments[0] || hasArguments[1] ? newGeneral() : Register::None;
    const FlagTest test = testCondition(function->operands(instruction)[0]);
    if (!hasArguments[1] && (hasArguments[0] || isNext(0)))
    {
        jumpIf(test.negated(), labelOf(1));
        leaveTo(0);
        return;
    }
    if (!hasArguments[0])
    {
        jumpIf(test, labelOf(0));
        leaveTo(1);
        return;
    }
    const Label second = encoder.newLabel();
    jumpIf(test.negated(), second);
    writeTargetArguments(instruction, 0);
    jumpToBlock(targets[0].block);
    encoder.bind(second);
    leaveTo(1);
}

void FastGenerator::generateSwitch(Instruction instruction)
{
    struct Case
    {
        std::uint64_t value;
        Label label;
    };

    const auto targets = function->targets(instruction);
    // Targets with arguments get a few instructions of their own.
    SmallVector<Label, 16> labels;
    bool hasArguments = false;
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        const bool needsStep = needsArguments(instruction, index);
        hasArguments |= needsStep;
        labels.push(needsStep ? encoder.newLabel()
                              : blockLabels[plan.position(targets[index].block)]);
    }
    moveScratch = hasArguments ? newGeneral() : Register::None;
    SmallVector<Case, 16> cases;
    for (std::size_t index = 1; index < targets.size(); ++index)
    {
        cases.push({function->constantWord(targets[index].caseValue).value_or(0), labels[index]});
    }
    std::ranges::sort(cases, {}, &Case::value);
    const Register value = takeExtended(function->operands(instruction)[0], Unsigned);
    const Register other = newGeneral();
    const auto compareWith = [&](std::uint64_t number)
    {
        if (number <= 0x7fffffff)
        {
            encoder.emitImmediate(Form::CmpRmImm, Width::Bits64, value,
                                  static_cast<std::int64_t>(number));
            return;
        }
        encoder.loadConstant(other, number);
        encoder.emit(Form::CmpRegRm, Width::Bits64, value, other);
    };

    constexpr std::size_t smallestTable = 4;
    const std::uint64_t range = cases.empty() ? 0 : cases.back().value - cases.front().value;
    if (cases.size() >= smallestTable && range / 4 < cases.size())
    {
        const std::uint64_t first = cases.front().value;
        if (first != 0)
        {
            encoder.loadConstant(other, first);
            encoder.emit(Form::SubRegRm, Width::Bits64, value, other);
        }
        compareWith(range);
        encoder.jumpIf(Condition::Above, labels[0]);
        JumpTable& table =
            jumpTables.emplace(JumpTable{.label = encoder.newLabel(), .targets = {}});
        for (std::uint64_t offset = 0; const Case& item : cases)
        {
            for (; offset < item.value - first; ++offset)
            {
                table.targets.push(labels[0]);
            }
            table.targets.push(item.label);
            ++offset;
        }
        encoder.loadLabelAddress(other, table.label);
        encoder.emit(Form::MovsxdRegRm32, Width::Bits64, value,
                     Address{.base = other, .index = value, .scaleLog2 = 2});
        encoder.emit(Form::AddRegRm, Width::Bits64, value, other);
        encoder.emit(Form::JmpRm, Width::Bits64, value);
    }
    else
    {
        // Halves the list until few cases are left.
        struct Part
        {
            std::size_t first;
            std::size_t end;
            Label label;
        };

        SmallVector<Part, 16> parts;
        parts.push({0, cases.size(), encoder.newLabel()});
        while (!parts.empty())
        {
            Part part = parts.pop();
            encoder.bind(part.label);
            while (part.end - part.first > 3)
            {
                const std::size_t middle = part.first + (part.end - part.first) / 2;
                const Label upper = encoder.newLabel();
                compareWith(cases[middle].value);
                encoder.jumpIf(Condition::Equal, cases[middle].label);
                encoder.jumpIf(Condition::Above, upper);
                parts.push({middle + 1, part.end, upper});
                part.end = middle;
            }
            for (std::size_t index = part.first; index < part.end; ++index)
            {
                compareWith(cases[index].value);
                encoder.jumpIf(Condition::Equal, cases[index].label);
            }
            encoder.jump(labels[0]);
        }
    }
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        if (needsArguments(instruction, index))
        {
            encoder.bind(labels[index]);
            writeTargetArguments(instruction, index);
            jumpToBlock(targets[index].block);
        }
    }
}

} // namespace blitz::x86
