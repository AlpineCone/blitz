#include "blitz/lil/function.hpp"

#include "blitz/lil/module.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <utility>

namespace blitz::lil
{
namespace
{

// Whether the text form can write the name without quotes.
bool isPlainName(std::string_view name)
{
    const auto isLetter = [](char character)
    {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
               character == '_' || character == '$';
    };
    const auto isInner = [&](char character)
    { return isLetter(character) || (character >= '0' && character <= '9') || character == '.'; };
    return !name.empty() && isLetter(name.front()) && std::ranges::all_of(name, isInner);
}

} // namespace

Function::Function(const Module& parent, Symbol own, Signature givenSignature)
    : owner(&parent), self(own), pointerWidth(parent.layout().pointerBits()),
      ownSignature(std::move(givenSignature))
{}

// Blocks

Block Function::addEntry()
{
    check(isDeclaration(), "the function already has an entry");
    const Block block = addBlock();
    for (const Parameter& parameter : ownSignature.parameters)
    {
        addParameter(block, parameter.type);
    }
    return block;
}

Block Function::addBlock()
{
    const Block block(blockTable.size());
    blockTable.emplace();
    data(block).previous = lastBlock;
    if (lastBlock.isValid())
    {
        data(lastBlock).next = block;
    }
    else
    {
        firstBlock = block;
    }
    lastBlock = block;
    return block;
}

Value Function::addParameter(Block block, Type type)
{
    SmallVector<Value, 4>& list = data(block).parameters;
    const Value value = addValue({.type = type,
                                  .owner = block.index(),
                                  .kind = ValueKind::Parameter,
                                  .index = static_cast<std::uint16_t>(list.size())});
    list.push(value);
    return value;
}

void Function::removeBlock(Block block)
{
    BlockData& removed = data(block);
    check(!removed.first.isValid(), "only empty blocks can be removed");
    (removed.previous.isValid() ? data(removed.previous).next : firstBlock) = removed.next;
    (removed.next.isValid() ? data(removed.next).previous : lastBlock) = removed.previous;
    removed.previous = {};
    removed.next = {};
}

void Function::moveBlock(Block block, Block before)
{
    if (block == before || data(block).next == before)
    {
        return;
    }
    BlockData& moved = data(block);
    (moved.previous.isValid() ? data(moved.previous).next : firstBlock) = moved.next;
    (moved.next.isValid() ? data(moved.next).previous : lastBlock) = moved.previous;
    BlockData& following = data(before);
    moved.next = before;
    moved.previous = following.previous;
    (following.previous.isValid() ? data(following.previous).next : firstBlock) = block;
    following.previous = block;
}

Instruction Function::terminator(Block block) const
{
    const Instruction last = data(block).last;
    return last.isValid() && operationInfo(opcode(last)).has(Trait::Terminator) ? last
                                                                                : Instruction();
}

// Values

Value Function::addValue(const ValueData& value)
{
    const Value handle(valueTable.size());
    valueTable.push(value);
    return handle;
}

Instruction Function::definition(Value value) const
{
    check(data(value).kind == ValueKind::Result, "only results have a defining instruction");
    return Instruction(data(value).owner);
}

// Constants

// The part of a constant that tells it apart from others of the same type and kind.
std::span<const std::uint64_t> Function::constantContent(const ValueData& value) const
{
    std::size_t count = 0;
    if (value.kind == ValueKind::Bits)
    {
        count = (value.type.elementBits(pointerWidth) + words::WordBits - 1) / words::WordBits;
    }
    else if (value.kind == ValueKind::Vector)
    {
        count = value.type.laneCount();
    }
    return count == 0 ? std::span<const std::uint64_t>()
                      : std::span(constantPool).subspan(value.owner, count);
}

std::uint64_t Function::constantHash(Value value) const
{
    const ValueData& constant = data(value);
    const std::span<const std::uint64_t> content = constantContent(constant);
    const std::uint64_t hash = combineHash(hashValue(constant.type), hashValue(constant.kind));
    const std::uint64_t single = constant.owner;
    return combineHash(hash, hashRange(content.empty() ? std::span(&single, 1) : content));
}

Value Function::addConstant(Type type, ValueKind kind, std::span<const std::uint64_t> content)
{
    const bool usesPool = kind == ValueKind::Bits || kind == ValueKind::Vector;
    const std::uint64_t hash =
        combineHash(combineHash(hashValue(type), hashValue(kind)), hashRange(content));
    const std::uint32_t found = constantIndex.find(hash, [&](std::uint32_t position)
    {
        const ValueData& other = valueTable[position];
        return other.type == type && other.kind == kind &&
               (usesPool ? std::ranges::equal(constantContent(other), content)
                         : other.owner == content[0]);
    });
    if (found != HashIndex::notFound)
    {
        return Value(found);
    }
    const std::uint64_t place = usesPool ? constantPool.size() : content[0];
    if (usesPool)
    {
        constantPool.append(content);
    }
    const Value value =
        addValue({.type = type, .owner = static_cast<std::uint32_t>(place), .kind = kind});
    constantIndex.insert(hash, value.index(),
                         [&](std::uint32_t position) { return constantHash(Value(position)); });
    return value;
}

Value Function::intConstant(Type type, const WideInt& value)
{
    check(type.holdsInts() && type.intWidth() == value.width(), "constant has the wrong width");
    const Value lane = addConstant(type.element(), ValueKind::Bits, value.asWords());
    return type.isVector() ? splatConstant(type, lane) : lane;
}

Value Function::intConstant(Type type, std::int64_t value)
{
    return intConstant(type, WideInt::fromSigned(type.intWidth(), value));
}

Value Function::floatConstant(Type type, const FloatValue& value)
{
    check(type.holdsFloats() && type.floatKind() == value.kind(), "constant has the wrong type");
    const WideInt bits = value.toBits();
    const Value lane = addConstant(type.element(), ValueKind::Bits, bits.asWords());
    return type.isVector() ? splatConstant(type, lane) : lane;
}

Value Function::floatConstant(Type type, double value)
{
    return floatConstant(type, FloatValue::fromHost(value).convert(type.floatKind()).value);
}

Value Function::nullPointer(Type type)
{
    check(type.holdsPointers(), "only pointers can be null");
    const std::uint64_t zero = 0;
    const Value lane = addConstant(type.element(), ValueKind::Bits, {&zero, 1});
    return type.isVector() ? splatConstant(type, lane) : lane;
}

Value Function::poison(Type type)
{
    const std::uint64_t zero = 0;
    return addConstant(type, ValueKind::Poison, {&zero, 1});
}

Value Function::address(Symbol symbol)
{
    const std::uint64_t index = symbol.index();
    return addConstant(Type::pointer(), ValueKind::Address, {&index, 1});
}

Value Function::splatConstant(Type vector, Value lane)
{
    check(vector.isVector() && type(lane) == vector.element() && isConstant(lane),
          "a constant vector needs constant lanes of its element type");
    if (data(lane).kind == ValueKind::Poison)
    {
        return poison(vector);
    }
    const std::uint64_t index = lane.index();
    return addConstant(vector, ValueKind::Splat, {&index, 1});
}

Value Function::vectorConstant(Type vector, std::span<const Value> lanes)
{
    check(lanes.size() == vector.laneCount() && !vector.isScalable(),
          "a constant vector needs one value for each lane");
    if (std::ranges::all_of(lanes, [&](Value lane) { return lane == lanes[0]; }))
    {
        return splatConstant(vector, lanes[0]);
    }
    SmallVector<std::uint64_t, 16> content;
    for (const Value lane : lanes)
    {
        check(type(lane) == vector.element() && isConstant(lane), "a lane has the wrong type");
        content.push(lane.index());
    }
    return addConstant(vector, ValueKind::Vector, content);
}

std::optional<WideInt> Function::constantBits(Value value) const
{
    const ValueData& constant = data(value);
    if (constant.kind == ValueKind::Splat)
    {
        return constantBits(Value(constant.owner));
    }
    if (constant.kind != ValueKind::Bits)
    {
        return std::nullopt;
    }
    return WideInt(constant.type.elementBits(pointerWidth), constantContent(constant));
}

std::optional<FloatValue> Function::constantFloat(Value value) const
{
    const std::optional<WideInt> bits = constantBits(value);
    if (!bits || !type(value).holdsFloats())
    {
        return std::nullopt;
    }
    return FloatValue::fromBits(type(value).floatKind(), *bits);
}

std::optional<std::uint64_t> Function::constantWord(Value value) const
{
    const ValueData& constant = data(value);
    if (constant.kind == ValueKind::Poison)
    {
        return 0;
    }
    if (constant.kind != ValueKind::Bits)
    {
        return std::nullopt;
    }
    const std::span<const std::uint64_t> content = constantContent(constant);
    return content.size() == 1 ? std::optional(content[0]) : std::nullopt;
}

SmallVector<Value, 16> Function::constantLanes(Value value) const
{
    SmallVector<Value, 16> lanes;
    const ValueData& constant = data(value);
    check(constant.kind == ValueKind::Vector, "not a vector constant with separate lanes");
    for (const std::uint64_t lane : constantContent(constant))
    {
        lanes.push(Value(lane));
    }
    return lanes;
}

// Stack slots

Value Function::addSlot(std::uint64_t size, std::uint64_t alignment)
{
    check(std::has_single_bit(alignment), "alignment must be a power of two");
    const Value address = addValue({.type = Type::pointer(),
                                    .owner = static_cast<std::uint32_t>(slotTable.size()),
                                    .kind = ValueKind::Slot});
    slotTable.push({.size = size, .alignment = alignment, .address = address});
    return address;
}

// Instructions

Instruction Function::create(const InstructionInfo& info, std::span<const Value> operands,
                             std::span<const TargetOperands> targets,
                             std::span<const Type> variableResults)
{
    const OperationInfo& operation = operationInfo(info.opcode);
    const Instruction instruction(instructionTable.size());
    InstructionData item{.info = info};

    std::size_t operandCount = operands.size();
    for (const TargetOperands& target : targets)
    {
        operandCount += target.arguments.size();
    }
    item.operandCount = static_cast<std::uint32_t>(operandCount);
    item.poolStart = static_cast<std::uint32_t>(operandPool.size());
    std::size_t position = 0;
    const auto addOperands = [&](std::span<const Value> list)
    {
        if (operandCount > item.shortOperands.size())
        {
            operandPool.append(list);
            return;
        }
        for (const Value value : list)
        {
            item.shortOperands[position++] = value;
        }
    };
    addOperands(operands);
    item.extraStart = static_cast<std::uint32_t>(targetPool.size());
    item.extraCount = static_cast<std::uint32_t>(targets.size());
    for (const TargetOperands& target : targets)
    {
        addOperands(target.arguments);
        targetPool.push({.block = target.block,
                         .argumentCount = static_cast<std::uint32_t>(target.arguments.size()),
                         .caseValue = target.caseValue,
                         .weight = target.weight});
    }

    const auto addResult = [&](Type type)
    {
        const Value value = addValue({.type = type,
                                      .owner = instruction.index(),
                                      .kind = ValueKind::Result,
                                      .index = static_cast<std::uint16_t>(item.resultCount)});
        if (item.resultCount++ == 0)
        {
            item.firstResult = value;
        }
    };
    for (const Type type : variableResults)
    {
        addResult(type);
    }
    for (std::size_t index = 0; index < operation.resultCount(); ++index)
    {
        const Type type = typeForRule(operation.results[index], info.type, pointerWidth);
        addResult(type.isValid() ? type : Type::pointer());
    }
    instructionTable.push(item);
    ++floatingCount;
    return instruction;
}

Instruction Function::createShuffle(Type type, Value left, Value right,
                                    std::span<const std::uint32_t> lanes)
{
    const Value operandList[] = {left, right};
    const Instruction instruction = create({.opcode = Opcode::Shuffle, .type = type}, operandList);
    data(instruction).extraStart = static_cast<std::uint32_t>(lanePool.size());
    data(instruction).extraCount = static_cast<std::uint32_t>(lanes.size());
    lanePool.append(lanes);
    return instruction;
}

void Function::append(Block block, Instruction instruction)
{
    check(isFloating(instruction), "the instruction already has a place");
    BlockData& target = data(block);
    InstructionData& item = data(instruction);
    item.block = block;
    item.previous = target.last;
    item.next = {};
    (target.last.isValid() ? data(target.last).next : target.first) = instruction;
    target.last = instruction;
    --floatingCount;
}

void Function::insertBefore(Instruction position, Instruction instruction)
{
    check(isFloating(instruction), "the instruction already has a place");
    InstructionData& following = data(position);
    InstructionData& item = data(instruction);
    item.block = following.block;
    item.previous = following.previous;
    item.next = position;
    (following.previous.isValid() ? data(following.previous).next : data(following.block).first) =
        instruction;
    following.previous = instruction;
    --floatingCount;
}

void Function::detach(Instruction instruction)
{
    InstructionData& item = data(instruction);
    check(item.block.isValid(), "the instruction already floats");
    BlockData& holder = data(item.block);
    (item.previous.isValid() ? data(item.previous).next : holder.first) = item.next;
    (item.next.isValid() ? data(item.next).previous : holder.last) = item.previous;
    item.block = {};
    item.previous = {};
    item.next = {};
    ++floatingCount;
}

void Function::erase(Instruction instruction)
{
    if (block(instruction).isValid())
    {
        detach(instruction);
    }
    data(instruction).info.opcode = Opcode::Erased;
    --floatingCount;
}

std::span<const Value> Function::operands(Instruction instruction) const
{
    const InstructionData& item = data(instruction);
    return item.operandCount <= item.shortOperands.size()
               ? std::span<const Value>(item.shortOperands).first(item.operandCount)
               : std::span<const Value>(operandPool).subspan(item.poolStart, item.operandCount);
}

void Function::setOperand(Instruction instruction, std::size_t index, Value value)
{
    InstructionData& item = data(instruction);
    check(index < item.operandCount, "operand index out of range");
    (item.operandCount <= item.shortOperands.size() ? item.shortOperands[index]
                                                    : operandPool[item.poolStart + index]) = value;
}

std::span<const BlockTarget> Function::targets(Instruction instruction) const
{
    const InstructionData& item = data(instruction);
    return item.info.opcode == Opcode::Shuffle
               ? std::span<const BlockTarget>()
               : std::span<const BlockTarget>(targetPool).subspan(item.extraStart, item.extraCount);
}

std::span<const Value> Function::targetArguments(Instruction instruction, std::size_t index) const
{
    // The arguments of all targets stand after the other operands.
    const std::span<const BlockTarget> list = targets(instruction);
    std::size_t fromEnd = 0;
    for (std::size_t later = index; later < list.size(); ++later)
    {
        fromEnd += list[later].argumentCount;
    }
    const std::span<const Value> all = operands(instruction);
    return all.subspan(all.size() - fromEnd, list[index].argumentCount);
}

std::span<const std::uint32_t> Function::shuffleLanes(Instruction instruction) const
{
    const InstructionData& item = data(instruction);
    check(item.info.opcode == Opcode::Shuffle, "only shuffles have lanes");
    return std::span<const std::uint32_t>(lanePool).subspan(item.extraStart, item.extraCount);
}

// Signatures

SignatureHandle Function::addSignature(const Signature& signature)
{
    const auto* found = std::ranges::find(signatureTable, signature);
    const auto index = static_cast<std::size_t>(found - signatureTable.begin());
    if (index == signatureTable.size())
    {
        signatureTable.push(signature);
    }
    return SignatureHandle(index);
}

const Signature& Function::calleeSignature(Instruction call) const
{
    const InstructionInfo& item = info(call);
    switch (item.opcode)
    {
    case Opcode::CallIndirect:
    case Opcode::TailCallIndirect:
    case Opcode::InvokeIndirect:
        return signature(item.signature());
    default:
        const Function* callee = module().function(item.symbol());
        check(callee != nullptr, "the callee is not a function");
        return callee->signature();
    }
}

// Names and source positions

template <typename Item>
void Function::NameTable<Item>::assign(Item item, std::string_view name)
{
    if (!isPlainName(name))
    {
        return;
    }
    std::string unique(name);
    for (std::size_t number = 1; owners.contains(unique); ++number)
    {
        unique = std::format("{}.{}", name, number);
    }
    const auto position = static_cast<std::uint32_t>(texts.size());
    owners.insert(unique, item);
    names[item] = position;
    texts.push_back(std::move(unique));
}

void Function::setName(Value value, std::string_view name)
{
    check(!isConstant(value), "constants have no name");
    valueNames.assign(value, name);
}

void Function::setName(Block block, std::string_view name)
{
    if (name != "floating" && name != "true" && name != "false")
    {
        blockNames.assign(block, name);
    }
}

void Function::setLocation(Instruction instruction, SourceLocation location)
{
    if (locations.size() <= instruction.index())
    {
        locations.resize(instructionTable.size());
    }
    locations[instruction.index()] = location;
}

SourceLocation Function::location(Instruction instruction) const
{
    return instruction.index() < locations.size() ? locations[instruction.index()]
                                                  : SourceLocation();
}

} // namespace blitz::lil
