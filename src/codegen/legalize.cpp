#include "codegen/legalize.hpp"

#include "codegen/functionLegalizer.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <utility>

namespace blitz::codegen
{

using lil::IntPredicate;
using lil::PassKind;
using lil::TargetOperands;

// Modules

namespace
{

bool isDoubleFma(const lil::InstructionInfo& info)
{
    return info.opcode == lil::Opcode::Fma &&
           info.type.element() == lil::Type::floatingPoint(FloatKind::F64);
}

bool hasDoubleFma(const CpuFeatures& features)
{
    return features.arch() != Arch::X86_64 || features.has(CpuFeature::Fma);
}

} // namespace

bool Legalizer::isNeeded(const lil::Function& function, const CpuFeatures& features)
{
    // A function that ends with another call has no values for its results.
    if (std::ranges::any_of(function.signature().results, isSplit))
    {
        return true;
    }
    for (std::size_t index = 0; index < function.valueCapacity(); ++index)
    {
        if (isSplit(function.type(lil::Value(index))))
        {
            return true;
        }
    }
    const bool hasFma = hasDoubleFma(features);
    for (std::size_t index = 0; index < function.instructionCapacity(); ++index)
    {
        const lil::InstructionInfo& info = function.info(lil::Instruction(index));
        if (info.opcode == lil::Opcode::VScale || (!hasFma && isDoubleFma(info)))
        {
            return true;
        }
    }
    return false;
}

Legalizer::Legalizer(const lil::Module& source, const CpuFeatures& features)
    : hasFma(hasDoubleFma(features)), declarations(source.target()), runtime([&]() -> lil::Module&
{
    for (std::size_t index = 0; index < source.symbolCount(); ++index)
    {
        const lil::Symbol symbol(index);
        const lil::SymbolInfo& info = source.info(symbol);
        const lil::Function* const function = source.function(symbol);
        lil::Symbol copy;
        if (function != nullptr)
        {
            copy =
                declarations
                    .addFunction(source.name(symbol),
                                 splitSignature(function->signature(), source.target()).signature,
                                 info.linkage)
                    .symbol();
        }
        else
        {
            const lil::Global& global = *source.global(symbol);
            copy = declarations.addGlobal(source.name(symbol),
                                          {.isConst = global.isConst,
                                           .isThreadLocal = global.isThreadLocal,
                                           .isDeclaration = true},
                                          info.linkage);
        }
        check(copy == symbol, "the symbols have to keep their numbers");
        declarations.info(copy).visibility = info.visibility;
        declarations.info(copy).alignment = info.alignment;
    }
    return declarations;
}())
{}

Legalizer::Legalized Legalizer::legalize(const lil::Function& function) const
{
    return FunctionLegalizer(function, declarations, runtime, hasFma).run();
}

// Functions

FunctionLegalizer::FunctionLegalizer(const lil::Function& function, const lil::Module& declarations,
                                     const RuntimeSymbols& runtime, bool canFuse)
    : FunctionLegalizer(function, declarations, runtime, canFuse,
                        splitSignature(function.signature(), declarations.target()))
{}

FunctionLegalizer::FunctionLegalizer(const lil::Function& function, const lil::Module& declarations,
                                     const RuntimeSymbols& runtime, bool canFuse,
                                     SplitSignature&& split)
    : source(function), ownSplit(std::move(split)),
      result(declarations, function.symbol(), ownSplit.signature), builder(result), scratch(result),
      math(result, builder, scratch, runtime), floats(result, builder, scratch, math),
      hasFma(canFuse)
{}

bool FunctionLegalizer::hasOwn(const InstructionInfo& info) const
{
    return hasFma || !isDoubleFma(info);
}

void FunctionLegalizer::unsupported(std::string message)
{
    errors.push_back({.instruction = current, .message = std::move(message)});
}

Legalizer::Legalized FunctionLegalizer::run()
{
    check(!source.hasFloating(), "every operation needs a place");
    result.inlineHint = source.inlineHint;
    result.isCold = source.isCold;
    plan.begin(source);
    partsOf.resize(source.valueCapacity());
    blocks.resize(source.blockCapacity());
    for (const Block block : plan.order())
    {
        if (block == source.entry())
        {
            blocks[block.index()] = result.addEntry();
            builder.setBlock(result.entry());
            receiveParameters();
            continue;
        }
        const Block copy = result.addBlock();
        blocks[block.index()] = copy;
        for (const Value parameter : source.parameters(block))
        {
            Parts values;
            for (const Type type : partTypes(typeOf(parameter)))
            {
                values.push(result.addParameter(copy, type));
            }
            define(parameter, values);
        }
    }
    for (const lil::SlotData& slot : source.slots())
    {
        define(slot.address, Parts{result.addSlot(slot.size, slot.alignment)});
    }
    for (const Block block : plan.order())
    {
        builder.setBlock(blocks[block.index()]);
        for (const Instruction instruction : source.instructions(block))
        {
            current = instruction;
            builder.setLocation(source.location(instruction));
            lower(instruction);
            scratch.releaseAll();
        }
    }
    return {.function = std::move(result), .errors = std::move(errors)};
}

void FunctionLegalizer::receiveParameters()
{
    std::span<const Value> incoming = result.parameters(result.entry());
    if (ownSplit.hasResultsInMemory)
    {
        resultMemory = incoming[0];
        incoming = incoming.subspan(1);
    }
    const auto parameters = source.parameters();
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        const Type type = typeOf(parameters[index]);
        if (ownSplit.parameters[index].form == PassForm::Memory)
        {
            define(parameters[index], loadValue(type, incoming[0], naturalAlignment(type), {}));
            incoming = incoming.subspan(1);
            continue;
        }
        define(parameters[index], receive(type, ownSplit.parameters[index], incoming));
    }
    scratch.releaseAll();
}

// Takes the next value from a list, however it travelled.
FunctionLegalizer::Parts FunctionLegalizer::receive(Type type, const Passing& passing,
                                                    std::span<const Value>& incoming)
{
    const std::size_t count = passing.form == PassForm::Whole ? 1 : partTypes(type).size();
    const Parts values(incoming.first(count));
    incoming = incoming.subspan(count);
    return passing.form == PassForm::Whole ? fromWhole(passing.whole, values[0], type) : values;
}

std::span<const lil::Value> FunctionLegalizer::ownOperands(Instruction instruction) const
{
    std::span<const Value> all = source.operands(instruction);
    for (const lil::BlockTarget& target : source.targets(instruction))
    {
        all = all.first(all.size() - target.argumentCount);
    }
    return all;
}

void FunctionLegalizer::lower(Instruction instruction)
{
    using enum Opcode;
    const Opcode opcode = source.opcode(instruction);
    switch (opcode)
    {
    case Call:
    case CallIndirect:
    case TailCall:
    case TailCallIndirect:
    case Invoke:
    case InvokeIndirect:
        lowerCall(instruction);
        return;
    case Return:
        lowerReturn(instruction);
        return;
    case VScale:
        // Vectors have one unit until a processor offers longer ones.
        define(source.result(instruction),
               Parts(math.constant(source.info(instruction).type.intWidth(), 1)));
        return;
    default:
        break;
    }
    const auto isPlain = [&](Value value) { return !isSplit(typeOf(value)); };
    const auto results = source.results(instruction);
    if (hasOwn(source.info(instruction)) &&
        std::ranges::all_of(ownOperands(instruction), isPlain) &&
        std::all_of(results.begin(), results.end(), isPlain))
    {
        copy(instruction);
        return;
    }
    switch (opcode)
    {
    case Switch:
        lowerSwitch(instruction);
        break;
    case Bitcast:
        lowerBitcast(instruction);
        break;
    case Extract:
        lowerExtract(instruction);
        break;
    case Insert:
        lowerInsert(instruction);
        break;
    case Shuffle:
        lowerShuffle(instruction);
        break;
    case Reduce:
        lowerReduce(instruction);
        break;
    case Load:
        lowerLoad(instruction);
        break;
    case Store:
        lowerStore(instruction);
        break;
    case LoadMasked:
    case StoreMasked:
    case LoadGather:
    case StoreScatter:
        lowerMasked(instruction);
        break;
    case AtomicLoad:
    case AtomicStore:
    case AtomicRmw:
    case AtomicCas:
    {
        unsupported(std::format("atomic access to `{}` is not supported yet",
                                source.info(instruction).type.toString()));
        for (const Value value : results)
        {
            define(value, poisonParts(typeOf(value)));
        }
        break;
    }
    default:
        lowerLanes(instruction);
        break;
    }
}

// Repeats an instruction whose own operands and results stay the same.
void FunctionLegalizer::copy(Instruction instruction)
{
    SmallVector<Value, 8> operands;
    for (const Value operand : ownOperands(instruction))
    {
        operands.push(single(operand));
    }
    const auto oldResults = source.results(instruction);
    SmallVector<Type, 2> types;
    if (lil::operationInfo(source.opcode(instruction)).has(lil::Trait::Variable))
    {
        for (const Value value : oldResults)
        {
            types.push(typeOf(value));
        }
    }
    InstructionInfo info = source.info(instruction);
    std::vector<Parts> storage;
    const Instruction copied =
        builder.emit(info, operands, splitTargets(instruction, storage), types);
    const auto newResults = result.results(copied);
    for (std::size_t index = 0; index < oldResults.size(); ++index)
    {
        define(oldResults[index], Parts{newResults[index]});
    }
}

SmallVector<TargetOperands, 4> FunctionLegalizer::splitTargets(Instruction instruction,
                                                               std::vector<Parts>& storage)
{
    SmallVector<TargetOperands, 4> targets;
    const auto old = source.targets(instruction);
    storage.resize(old.size());
    for (std::size_t index = 0; index < old.size(); ++index)
    {
        for (const Value argument : source.targetArguments(instruction, index))
        {
            storage[index].append(parts(argument));
        }
        const bool hasCase =
            old[index].caseValue.isValid() && !isSplit(typeOf(old[index].caseValue));
        targets.push({.block = blocks[old[index].block.index()],
                      .arguments = storage[index],
                      .caseValue = hasCase ? single(old[index].caseValue) : Value(),
                      .weight = old[index].weight});
    }
    return targets;
}

// Chooses by the lowest word first, and then compares the others.
void FunctionLegalizer::lowerSwitch(Instruction instruction)
{
    const Value value = source.operands(instruction)[0];
    const std::uint32_t width = typeOf(value).intWidth();
    const Words words(parts(value));
    std::vector<Parts> storage;
    const SmallVector<TargetOperands, 4> targets = splitTargets(instruction, storage);
    std::map<std::uint64_t, SmallVector<std::size_t, 2>> groups;
    for (std::size_t index = 1; index < targets.size(); ++index)
    {
        const Value low = parts(source.targets(instruction)[index].caseValue)[0];
        groups[result.constantWord(low).value_or(0)].push(index);
    }
    const Block start = builder.block();
    SmallVector<TargetOperands, 8> first;
    first.push(targets[0]);
    for (const auto& [low, members] : groups)
    {
        builder.setBlock(result.addBlock());
        first.push(
            {.block = builder.block(), .caseValue = math.number(static_cast<std::int64_t>(low))});
        for (std::size_t place = 0; place < members.size(); ++place)
        {
            const Words wanted(parts(source.targets(instruction)[members[place]].caseValue));
            const Value isEqual = math.compare(IntPredicate::Equal, width, words, wanted);
            const bool isLast = place + 1 == members.size();
            TargetOperands otherwise = targets[0];
            otherwise.weight = 0;
            if (!isLast)
            {
                otherwise = {.block = result.addBlock()};
            }
            TargetOperands match = targets[members[place]];
            match.caseValue = {};
            match.weight = 0;
            builder.branch(isEqual, match, otherwise);
            builder.setBlock(otherwise.block);
        }
    }
    builder.setBlock(start);
    builder.switchOn(words[0], first);
}

// Calls

// Reads all results from memory.
FunctionLegalizer::Parts FunctionLegalizer::loadResults(std::span<const Type> types, Value memory)
{
    Parts values;
    std::uint64_t offset = 0;
    for (const Type type : types)
    {
        const MemoryLayout layout = lil::memoryLayout(type, result.module().layout());
        offset = alignTo(offset, layout.alignment);
        values.append(loadValue(type, offsetBy(memory, offset), layout.alignment, {}));
        offset += layout.size;
    }
    return values;
}

void FunctionLegalizer::lowerCall(Instruction instruction)
{
    using enum Opcode;
    const Opcode opcode = source.opcode(instruction);
    const bool isIndirect =
        opcode == CallIndirect || opcode == TailCallIndirect || opcode == InvokeIndirect;
    const bool isTail = opcode == TailCall || opcode == TailCallIndirect;
    const lil::Signature& signature = source.calleeSignature(instruction);
    const Target& target = result.module().target();
    const SplitSignature split = splitSignature(signature, target);
    auto arguments = ownOperands(instruction);
    Parts operands;
    if (isIndirect)
    {
        operands.push(single(arguments[0]));
        arguments = arguments.subspan(1);
    }

    Value memory;
    if (split.hasResultsInMemory)
    {
        // A tail call hands on the place that this function got.
        memory = isTail ? resultMemory : scratch.take(split.resultSize);
        operands.push(memory);
    }
    ArgumentCounter registers(target);
    for (const lil::Parameter& parameter : split.signature.parameters)
    {
        if (parameter.pass != PassKind::ByValue)
        {
            registers.next(parameter.type);
        }
    }
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        const Value argument = arguments[index];
        const bool isExtra = index >= signature.parameters.size();
        const Passing passing =
            isExtra ? registers.next(typeOf(argument)) : split.parameters[index];
        if (passing.form == PassForm::Whole)
        {
            operands.push(toWhole(passing.whole, argument));
        }
        else if (passing.form == PassForm::Memory)
        {
            if (isExtra)
            {
                unsupported(std::format("passing `{}` in memory to a function with `...` is not "
                                        "supported yet",
                                        typeOf(argument).toString()));
            }
            const Type type = typeOf(argument);
            const std::uint64_t alignment = naturalAlignment(type);
            const Value place =
                scratch.take(lil::memoryLayout(type, result.module().layout()).size);
            storeValue(argument, place, std::min<std::uint64_t>(alignment, 16), {});
            operands.push(place);
        }
        else
        {
            operands.append(parts(argument));
        }
    }

    InstructionInfo info = source.info(instruction);
    if (isIndirect)
    {
        info.immediate = result.addSignature(split.signature).index();
    }
    std::vector<Parts> storage;
    SmallVector<TargetOperands, 4> targets = splitTargets(instruction, storage);
    const auto results = source.results(instruction);
    if (!targets.empty())
    {
        const bool hasWhole = std::ranges::any_of(split.results, [](const Passing& passing)
        { return passing.form == PassForm::Whole; });
        if (split.hasResultsInMemory || hasWhole)
        {
            // The results change their form on the way to the next block.
            const Block edge = result.addBlock();
            Parts incoming;
            for (const Type type : split.signature.results)
            {
                incoming.push(result.addParameter(edge, type));
            }
            const TargetOperands next = targets[0];
            targets[0] = {.block = edge, .weight = next.weight};
            builder.emit(info, operands, targets);
            builder.setBlock(edge);
            Parts all = receiveResults(signature, split, incoming, memory);
            all.append(next.arguments);
            builder.jump(next.block, all);
            return;
        }
        builder.emit(info, operands, targets);
        return;
    }
    const Instruction call = builder.emit(info, operands, {},
                                          isTail ? std::span<const Type>()
                                                 : std::span<const Type>(split.signature.results));
    if (results.empty())
    {
        return;
    }
    Parts incoming;
    for (const Value value : result.results(call))
    {
        incoming.push(value);
    }
    const Parts values = receiveResults(signature, split, incoming, memory);
    std::span<const Value> rest = values;
    for (const Value value : results)
    {
        const std::size_t count = partTypes(typeOf(value)).size();
        define(value, rest.first(count));
        rest = rest.subspan(count);
    }
}

// The parts of all results of a call.
FunctionLegalizer::Parts FunctionLegalizer::receiveResults(const lil::Signature& signature,
                                                           const SplitSignature& split,
                                                           std::span<const Value> incoming,
                                                           Value memory)
{
    if (split.hasResultsInMemory)
    {
        return loadResults(signature.results, memory);
    }
    Parts values;
    for (std::size_t index = 0; index < signature.results.size(); ++index)
    {
        values.append(receive(signature.results[index], split.results[index], incoming));
    }
    return values;
}

void FunctionLegalizer::lowerReturn(Instruction instruction)
{
    Parts values;
    std::uint64_t offset = 0;
    const auto operands = source.operands(instruction);
    for (std::size_t index = 0; index < operands.size(); ++index)
    {
        const Value operand = operands[index];
        const Passing& passing = ownSplit.results[index];
        if (ownSplit.hasResultsInMemory)
        {
            const MemoryLayout layout =
                lil::memoryLayout(typeOf(operand), result.module().layout());
            offset = alignTo(offset, layout.alignment);
            storeValue(operand, offsetBy(resultMemory, offset), layout.alignment, {});
            offset += layout.size;
        }
        else if (passing.form == PassForm::Whole)
        {
            values.push(toWhole(passing.whole, operand));
        }
        else
        {
            values.append(parts(operand));
        }
    }
    builder.ret(values);
}

} // namespace blitz::codegen
