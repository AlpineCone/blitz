#include "codegen/functionLegalizer.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <utility>

// Values, vectors and memory in the legalizer.
namespace blitz::codegen
{

using lil::CombineKind;
using lil::Flag;
using lil::Flags;
using lil::IntPredicate;
using lil::ValueKind;

namespace
{

constexpr lil::Type Word = lil::Type::integer(64);

lil::Opcode opcodeOf(CombineKind kind)
{
    using enum lil::Opcode;
    switch (kind)
    {
    case CombineKind::Add:
        return Add;
    case CombineKind::And:
        return And;
    case CombineKind::Or:
        return Or;
    case CombineKind::Xor:
        return Xor;
    case CombineKind::MinS:
        return MinS;
    case CombineKind::MinU:
        return MinU;
    case CombineKind::MaxS:
        return MaxS;
    case CombineKind::MaxU:
        return MaxU;
    case CombineKind::Mul:
        return Mul;
    case CombineKind::FAdd:
        return FAdd;
    case CombineKind::FMul:
        return FMul;
    case CombineKind::FMin:
        return FMin;
    case CombineKind::FMax:
        return FMax;
    case CombineKind::FMinNum:
        return FMinNum;
    case CombineKind::FMaxNum:
        return FMaxNum;
    default:
        fatalError("not a reduction");
    }
}

// What is known about an address some bytes behind an aligned one.
std::uint64_t alignmentAt(std::uint64_t alignment, std::uint64_t offset)
{
    return offset == 0 ? alignment : std::min(alignment, offset & (0 - offset));
}

} // namespace

// Parts

std::span<const lil::Value> FunctionLegalizer::parts(Value value)
{
    if (partsOf[value.index()].empty())
    {
        check(source.isConstant(value), "the value is not defined yet");
        define(value, constantParts(value));
    }
    return partsOf[value.index()];
}

void FunctionLegalizer::define(Value value, std::span<const Value> values)
{
    partsOf[value.index()] = arena.copyArray(values);
}

FunctionLegalizer::Parts FunctionLegalizer::poisonParts(Type type)
{
    Parts values;
    for (const Type part : partTypes(type))
    {
        values.push(result.poison(part));
    }
    return values;
}

FunctionLegalizer::Parts FunctionLegalizer::constantParts(Value value)
{
    const Type type = typeOf(value);
    const lil::ValueData& data = source.data(value);
    switch (data.kind)
    {
    case ValueKind::Address:
        return {result.address(lil::Symbol(data.owner))};
    case ValueKind::Splat:
    {
        const auto element = parts(Value(data.owner));
        Parts values;
        for (std::uint32_t index = 0; index < type.laneCount(); ++index)
        {
            values.append(element);
        }
        return values;
    }
    case ValueKind::Vector:
    {
        Parts values;
        for (const Value element : source.constantLanes(value))
        {
            values.append(parts(element));
        }
        return values;
    }
    case ValueKind::Bits:
        if (type.isPointer())
        {
            return {result.nullPointer(type)};
        }
        if (const auto number = source.constantFloat(value))
        {
            return isSoftFloat(type) ? Parts(math.constant(number->toBits()))
                                     : Parts{result.floatConstant(type, *number)};
        }
        if (const auto bits = source.constantBits(value))
        {
            return Parts(math.constant(*bits));
        }
        break;
    default:
        break;
    }
    return poisonParts(type);
}

Words FunctionLegalizer::lane(Value value, std::size_t index)
{
    const auto all = parts(value);
    const Type type = typeOf(value);
    if (!type.isVector())
    {
        return Words(all);
    }
    const std::size_t count = all.size() / type.laneCount();
    return Words(all.subspan(index * count, count));
}

Words FunctionLegalizer::toInteger(Type element, const Words& value)
{
    return element.holdsFloats() ? floats.toBits(element, value) : value;
}

Words FunctionLegalizer::fromInteger(Type element, const Words& bits)
{
    return element.holdsFloats() ? floats.fromBits(element, bits) : bits;
}

Words FunctionLegalizer::pack(Value value)
{
    const Type type = typeOf(value);
    const std::uint32_t bits = bitsOf(type.element());
    Words words;
    std::uint64_t position = 0;
    // Adds bits at the current position or behind it. The rest of the word is still zero.
    const auto add = [&](std::size_t index, Value part)
    {
        if (index < words.size())
        {
            words[index] = builder.bitOr(words[index], part);
        }
        else
        {
            words.push(part);
        }
    };
    for (std::uint32_t index = 0; index < type.laneCount(); ++index)
    {
        for (Value part :
             math.widen(toInteger(type.element(), lane(value, index)), bits, Signedness::Unsigned))
        {
            const std::uint64_t shift = position % 64;
            const std::uint64_t width =
                std::min<std::uint64_t>(64, bits - (position - std::uint64_t{index} * bits));
            const Value amount = math.number(static_cast<std::int64_t>(shift));
            add(position / 64, shift == 0 ? part : builder.binary(Opcode::Shl, part, amount));
            if (shift + width > 64)
            {
                const Value rest = math.number(static_cast<std::int64_t>(64 - shift));
                add(position / 64 + 1, builder.binary(Opcode::ShrU, part, rest));
            }
            position += width;
        }
    }
    return words;
}

FunctionLegalizer::Parts FunctionLegalizer::unpack(const Words& words, Type type)
{
    Parts values;
    const std::uint32_t bits = bitsOf(type.element());
    for (std::uint32_t index = 0; index < type.laneCount(); ++index)
    {
        Words lanes;
        for (std::uint32_t offset = 0; offset < bits; offset += 64)
        {
            const std::uint64_t position = std::uint64_t{index} * bits + offset;
            const std::uint64_t shift = position % 64;
            const Value amount = math.number(static_cast<std::int64_t>(shift));
            const Value low = words[position / 64];
            const Type part = Type::integer(std::min(bits - offset, 64U));
            Value word =
                shift == 0 ? low
                : shift + part.intWidth() <= 64
                    ? builder.binary(Opcode::ShrU, low, amount)
                    : builder.ternary(Opcode::FunnelR, words[position / 64 + 1], low, amount);
            if (part != Word)
            {
                word = builder.convert(Opcode::Trunc, part, word);
            }
            lanes.push(word);
        }
        values.append(fromInteger(type.element(), lanes));
    }
    return values;
}

lil::Value FunctionLegalizer::toWhole(Type whole, Value value)
{
    const Words words = pack(value);
    if (whole.isFloat() && whole.elementBits(64) > 64)
    {
        const Value memory = scratch.take(16);
        math.storeWords(words, memory);
        return builder.load(whole, memory);
    }
    const Type bits = Type::integer(whole.elementBits(64));
    const Value low = bits == Word ? words[0] : builder.convert(Opcode::Trunc, bits, words[0]);
    return whole.isInt() ? low : builder.convert(Opcode::Bitcast, whole, low);
}

FunctionLegalizer::Parts FunctionLegalizer::fromWhole(Type whole, Value value, Type type)
{
    if (whole.isFloat() && whole.elementBits(64) > 64)
    {
        const Value memory = scratch.take(16);
        builder.store(value, memory);
        return unpack(math.loadWords(memory, 2), type);
    }
    const Type bits = Type::integer(whole.elementBits(64));
    const Value low = whole.isInt() ? value : builder.convert(Opcode::Bitcast, bits, value);
    return unpack({bits == Word ? low : builder.convert(Opcode::ZExt, Word, low)}, type);
}

// Operations on each lane

void FunctionLegalizer::lowerLanes(Instruction instruction)
{
    const auto operands = source.operands(instruction);
    const auto results = source.results(instruction);
    InstructionInfo info = source.info(instruction);
    SmallVector<Type, 3> types;
    std::uint32_t count = 1;
    for (const Value operand : operands)
    {
        types.push(typeOf(operand).element());
        count = std::max(count, typeOf(operand).laneCount());
    }
    for (const Value value : results)
    {
        count = std::max(count, typeOf(value).laneCount());
    }
    info.type = info.type.element();
    SmallVector<Parts, 2> values;
    values.resize(results.size());
    for (std::uint32_t index = 0; index < count; ++index)
    {
        SmallVector<Words, 3> lanes;
        for (const Value operand : operands)
        {
            lanes.push(lane(operand, index));
        }
        const SmallVector<Words, 2> made = lowerElement(info, types, lanes);
        for (std::size_t number = 0; number < results.size(); ++number)
        {
            values[number].append(made[number]);
        }
    }
    for (std::size_t number = 0; number < results.size(); ++number)
    {
        define(results[number], values[number]);
    }
}

SmallVector<Words, 2> FunctionLegalizer::lowerElement(const InstructionInfo& info,
                                                      std::span<const Type> types,
                                                      std::span<const Words> operands)
{
    using enum Opcode;
    SmallVector<Words, 2> results;
    switch (info.opcode)
    {
    case Select:
        results.push(math.select(operands[0][0], operands[1], operands[2]));
        return results;
    case Splat:
        results.push(operands[0]);
        return results;
    case Freeze:
        results.emplace();
        for (const Value word : operands[0])
        {
            results[0].push(builder.unary(Freeze, word));
        }
        return results;
    case Trunc:
    case SExt:
    case ZExt:
        if (isSplit(types[0]) || isSplit(info.type))
        {
            results.push(
                math.resize(operands[0], types[0].intWidth(), info.type.intWidth(),
                            info.opcode == SExt ? Signedness::Signed : Signedness::Unsigned));
            return results;
        }
        break;
    case IToFS:
    case IToFU:
        if (isSplit(types[0]) || isSplit(info.type))
        {
            results.push(floats.fromInteger(types[0], info.type, operands[0],
                                            info.opcode == IToFS ? Signedness::Signed
                                                                 : Signedness::Unsigned));
            return results;
        }
        break;
    case FToIS:
    case FToIU:
    case FToITrapS:
    case FToITrapU:
        if (isSplit(types[0]) || isSplit(info.type))
        {
            results.push(floats.toInteger(info, types[0], operands[0]));
            return results;
        }
        break;
    case FConvert:
        if (isSplit(types[0]) || isSplit(info.type))
        {
            results.push(floats.convert(types[0], info.type, operands[0]));
            return results;
        }
        break;
    case Fma:
        if (isSoftFloat(types[0]) || !hasOwn(info))
        {
            results.push(floats.apply(info, types[0], operands));
            return results;
        }
        break;
    default:
        if (!types.empty() && isSoftFloat(types[0]))
        {
            results.push(floats.apply(info, types[0], operands));
            return results;
        }
        if (!types.empty() && isSplit(types[0]))
        {
            return math.apply(info, types[0].intWidth(), operands);
        }
        break;
    }
    SmallVector<Value, 3> singles;
    for (const Words& operand : operands)
    {
        singles.push(operand[0]);
    }
    for (const Value value : result.results(builder.emit(info, singles)))
    {
        results.push(Words{value});
    }
    return results;
}

// Operations that move lanes

void FunctionLegalizer::lowerBitcast(Instruction instruction)
{
    const Value target = source.result(instruction);
    define(target, unpack(pack(source.operands(instruction)[0]), typeOf(target)));
}

void FunctionLegalizer::lowerExtract(Instruction instruction)
{
    const Value vector = source.operands(instruction)[0];
    const Value index = source.operands(instruction)[1];
    const Type type = typeOf(vector);
    const Value target = source.result(instruction);
    if (const auto known = source.constantWord(index))
    {
        define(target, *known < type.laneCount() ? Parts(lane(vector, *known))
                                                 : poisonParts(type.element()));
        return;
    }
    // Every part takes 8 bytes. A wrong index must not lead outside.
    const auto all = parts(vector);
    const std::size_t count = all.size() / type.laneCount();
    const Value memory = scratch.take(all.size() * 8);
    for (std::size_t place = 0; place < all.size(); ++place)
    {
        builder.store(all[place], math.wordAt(memory, place));
    }
    const Value last = math.number(static_cast<std::int64_t>(type.laneCount()) - 1);
    const Value inside = builder.binary(Opcode::MinU, single(index), last);
    const Value start = builder.pointerAdd(memory, inside, count * 8);
    Parts values;
    for (const Type part : partTypes(type.element()))
    {
        values.push(builder.load(part, math.wordAt(start, values.size())));
    }
    define(target, values);
}

void FunctionLegalizer::lowerInsert(Instruction instruction)
{
    const auto operands = source.operands(instruction);
    const Type type = typeOf(operands[0]);
    const Words element = lane(operands[1], 0);
    const auto known = source.constantWord(operands[2]);
    Parts values;
    for (std::uint32_t index = 0; index < type.laneCount(); ++index)
    {
        const Words old = lane(operands[0], index);
        if (known)
        {
            values.append(*known == index ? element : old);
            continue;
        }
        const Value isHere = builder.compare(IntPredicate::Equal, single(operands[2]),
                                             math.number(static_cast<std::int64_t>(index)));
        values.append(math.select(isHere, element, old));
    }
    define(source.result(instruction), values);
}

void FunctionLegalizer::lowerShuffle(Instruction instruction)
{
    const auto operands = source.operands(instruction);
    const std::uint32_t count = typeOf(operands[0]).laneCount();
    Parts values;
    for (const std::uint32_t choice : source.shuffleLanes(instruction))
    {
        if (choice == lil::PoisonLane)
        {
            values.append(poisonParts(typeOf(operands[0]).element()));
        }
        else
        {
            values.append(lane(operands[choice / count], choice % count));
        }
    }
    define(source.result(instruction), values);
}

void FunctionLegalizer::lowerReduce(Instruction instruction)
{
    const Value vector = source.operands(instruction)[0];
    const InstructionInfo& info = source.info(instruction);
    const Type element = info.type.element();
    const Type types[] = {element, element};
    const InstructionInfo step = {
        .opcode = opcodeOf(info.detailAs<CombineKind>()), .flags = info.flags, .type = element};
    Words total = lane(vector, 0);
    for (std::uint32_t index = 1; index < info.type.laneCount(); ++index)
    {
        const Words operands[] = {total, lane(vector, index)};
        total = lowerElement(step, types, operands)[0];
    }
    define(source.result(instruction), total);
}

// Memory

lil::Value FunctionLegalizer::offsetBy(Value address, std::uint64_t bytes)
{
    return bytes == 0 ? address
                      : builder.pointerAdd(address, math.number(static_cast<std::int64_t>(bytes)));
}

Words FunctionLegalizer::loadScalar(Type type, Value address, std::uint64_t alignment, Flags flags)
{
    if (!isSplit(type))
    {
        return {builder.load(type, address, alignment, flags)};
    }
    if (type.isFloat())
    {
        return loadLane(type, address, alignment, flags);
    }
    Words words;
    for (std::size_t index = 0; index < WordMath::wordCount(type.intWidth()); ++index)
    {
        words.push(builder.load(Word, offsetBy(address, index * 8),
                                alignmentAt(alignment, index * 8), flags));
    }
    return math.narrow(std::move(words), type.intWidth());
}

void FunctionLegalizer::storeScalar(Type type, const Words& value, Value address,
                                    std::uint64_t alignment, Flags flags)
{
    if (!isSplit(type))
    {
        builder.store(value[0], address, alignment, flags);
        return;
    }
    if (type.isFloat())
    {
        storeLane(type, value, address, alignment, flags);
        return;
    }
    Words words = math.widen(value, type.intWidth(), Signedness::Unsigned);
    const std::uint64_t size = accessSize(type, result.module().layout());
    while (words.size() * 8 < size)
    {
        words.push(math.number(0));
    }
    for (std::size_t index = 0; index < words.size(); ++index)
    {
        builder.store(words[index], offsetBy(address, index * 8), alignmentAt(alignment, index * 8),
                      flags);
    }
}

Words FunctionLegalizer::loadBits(Value address, std::uint64_t bits, std::uint64_t alignment,
                                  Flags flags)
{
    Words words;
    const std::uint64_t size = (bits + 7) / 8;
    for (std::uint64_t offset = 0; offset < size;)
    {
        // The largest access that does not go too far.
        const std::uint64_t part = std::min<std::uint64_t>(std::bit_floor(size - offset), 8);
        const Type type = Type::integer(static_cast<std::uint32_t>(part * 8));
        Value value =
            builder.load(type, offsetBy(address, offset), alignmentAt(alignment, offset), flags);
        if (part != 8)
        {
            value = builder.convert(Opcode::ZExt, Word, value);
        }
        if (offset % 8 == 0)
        {
            words.push(value);
        }
        else
        {
            const Value shift = math.number(static_cast<std::int64_t>(offset % 8 * 8));
            words.back() = builder.bitOr(words.back(), builder.binary(Opcode::Shl, value, shift));
        }
        offset += part;
    }
    return words;
}

void FunctionLegalizer::storeBits(const Words& words, Value address, std::uint64_t bits,
                                  std::uint64_t alignment, Flags flags)
{
    const std::uint64_t size = (bits + 7) / 8;
    for (std::uint64_t offset = 0; offset < size;)
    {
        const std::uint64_t part = std::min<std::uint64_t>(std::bit_floor(size - offset), 8);
        Value value = words[offset / 8];
        if (offset % 8 != 0)
        {
            const Value shift = math.number(static_cast<std::int64_t>(offset % 8 * 8));
            value = builder.binary(Opcode::ShrU, value, shift);
        }
        if (part != 8)
        {
            value = builder.convert(Opcode::Trunc,
                                    Type::integer(static_cast<std::uint32_t>(part * 8)), value);
        }
        builder.store(value, offsetBy(address, offset), alignmentAt(alignment, offset), flags);
        offset += part;
    }
}

Words FunctionLegalizer::loadLane(Type element, Value address, std::uint64_t alignment, Flags flags)
{
    const std::uint32_t bits = bitsOf(element);
    if (!isSplit(element) && std::has_single_bit(bits))
    {
        return loadScalar(element, address, alignment, flags);
    }
    return fromInteger(element, math.narrow(loadBits(address, bits, alignment, flags), bits));
}

void FunctionLegalizer::storeLane(Type element, const Words& value, Value address,
                                  std::uint64_t alignment, Flags flags)
{
    const std::uint32_t bits = bitsOf(element);
    if (!isSplit(element) && std::has_single_bit(bits))
    {
        storeScalar(element, value, address, alignment, flags);
        return;
    }
    storeBits(math.widen(toInteger(element, value), bits, Signedness::Unsigned), address, bits,
              alignment, flags);
}

FunctionLegalizer::Parts FunctionLegalizer::loadValue(Type type, Value address,
                                                      std::uint64_t alignment, Flags flags)
{
    if (!type.isVector())
    {
        return Parts(loadScalar(type, address, alignment, flags));
    }
    const Type element = type.element();
    const std::uint64_t bits = bitsOf(element);
    const std::uint64_t count = type.laneCount();
    if (bits % 8 != 0)
    {
        // Poison in one lane must not reach the others.
        return unpack(loadBits(address, bits * count, alignment, flags | Flag::Frozen), type);
    }
    Parts values;
    for (std::uint64_t index = 0; index < count; ++index)
    {
        const std::uint64_t offset = index * bits / 8;
        values.append(
            loadLane(element, offsetBy(address, offset), alignmentAt(alignment, offset), flags));
    }
    return values;
}

void FunctionLegalizer::storeValue(Value value, Value address, std::uint64_t alignment, Flags flags)
{
    const Type type = typeOf(value);
    if (!type.isVector())
    {
        storeScalar(type, lane(value, 0), address, alignment, flags);
        return;
    }
    const Type element = type.element();
    const std::uint64_t bits = bitsOf(element);
    const std::uint64_t count = type.laneCount();
    if (bits % 8 != 0)
    {
        storeBits(pack(value), address, bits * count, alignment, flags);
        return;
    }
    for (std::uint32_t index = 0; index < count; ++index)
    {
        const std::uint64_t offset = index * bits / 8;
        storeLane(element, lane(value, index), offsetBy(address, offset),
                  alignmentAt(alignment, offset), flags);
    }
}

void FunctionLegalizer::lowerLoad(Instruction instruction)
{
    const InstructionInfo& info = source.info(instruction);
    define(source.result(instruction), loadValue(info.type, single(source.operands(instruction)[0]),
                                                 info.alignment(), info.flags));
}

void FunctionLegalizer::lowerStore(Instruction instruction)
{
    const InstructionInfo& info = source.info(instruction);
    const auto operands = source.operands(instruction);
    storeValue(operands[0], single(operands[1]), info.alignment(), info.flags);
}

// Lanes that are switched off use a place of their own instead, so there is no need to branch.
void FunctionLegalizer::lowerMasked(Instruction instruction)
{
    const InstructionInfo& info = source.info(instruction);
    const auto operands = source.operands(instruction);
    const bool isLoad = info.opcode == Opcode::LoadMasked || info.opcode == Opcode::LoadGather;
    const Value pointers = operands[isLoad ? 0 : 1];
    const Value mask = operands[isLoad ? 1 : 2];
    const Type pointerType = typeOf(pointers).element();
    if (pointerType != Type::pointer())
    {
        unsupported(
            std::format("masked access through `{}` is not supported yet", pointerType.toString()));
    }
    const Type element = info.type.element();
    const std::uint64_t size = bitsOf(element) / 8;
    const Value unused = scratch.take(size);
    Parts values;
    for (std::uint32_t index = 0; index < info.type.laneCount(); ++index)
    {
        Value address = lane(pointers, index)[0];
        std::uint64_t alignment = info.alignment();
        if (!typeOf(pointers).isVector())
        {
            address = offsetBy(address, index * size);
            alignment = alignmentAt(alignment, index * size);
        }
        alignment = std::min<std::uint64_t>(alignment, 16);
        const Value isOn = lane(mask, index)[0];
        address = builder.select(isOn, address, unused);
        if (isLoad)
        {
            values.append(math.select(isOn, loadLane(element, address, alignment, info.flags),
                                      lane(operands[2], index)));
        }
        else
        {
            storeLane(element, lane(operands[0], index), address, alignment, info.flags);
        }
    }
    if (isLoad)
    {
        define(source.result(instruction), values);
    }
}

} // namespace blitz::codegen
