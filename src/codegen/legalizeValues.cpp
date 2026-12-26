#include "codegen/functionLegalizer.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

// Values, vectors and memory in the legalizer.
namespace blitz::codegen
{

using lil::CombineKind;
using lil::Flag;
using lil::Flags;
using lil::FloatPredicate;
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
        if (type.isFloat())
        {
            return {result.floatConstant(type, *source.constantFloat(value))};
        }
        return Parts(math.constant(*source.constantBits(value)));
    default:
        return poisonParts(type);
    }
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
    if (!element.holdsFloats())
    {
        return value;
    }
    return {builder.convert(Opcode::Bitcast, Type::integer(bitsOf(element)), value[0])};
}

Words FunctionLegalizer::fromInteger(Type element, const Words& bits)
{
    if (!element.holdsFloats())
    {
        return bits;
    }
    return {builder.convert(Opcode::Bitcast, element, bits[0])};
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
        if (isSplit(types[0]))
        {
            results.push(integerToFloat(info, types[0], operands[0]));
            return results;
        }
        break;
    case FToIS:
    case FToIU:
    case FToITrapS:
    case FToITrapU:
        if (isSplit(info.type))
        {
            results.push(floatToInteger(info, types[0], operands[0][0]));
            return results;
        }
        break;
    default:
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

Words FunctionLegalizer::integerToFloat(const InstructionInfo& info, Type from, const Words& value)
{
    const FloatKind kind = info.type.floatKind();
    if (kind != FloatKind::F32 && kind != FloatKind::F64)
    {
        unsupported(std::format("converting `{}` to `{}` is not supported yet", from.toString(),
                                info.type.toString()));
        return {result.poison(info.type)};
    }
    const std::uint32_t width = from.intWidth();
    const bool isSigned = info.opcode == Opcode::IToFS;
    Words words = math.widen(value, width, isSigned ? Signedness::Signed : Signedness::Unsigned);
    const Value isNegative = isSigned ? math.isNegative(value, width) : Value();
    if (isSigned)
    {
        words = math.absolute(words);
    }
    const Value arguments[] = {math.spill(words, 64, Signedness::Unsigned),
                               math.number(static_cast<std::int64_t>(words.size()))};
    const Value magnitude = math.callRuntime(kind == FloatKind::F32 ? RuntimeFunction::WordsToF32
                                                                    : RuntimeFunction::WordsToF64,
                                             arguments)[0];
    if (!isSigned)
    {
        return {magnitude};
    }
    return {builder.select(isNegative, builder.unary(Opcode::FNeg, magnitude), magnitude)};
}

Words FunctionLegalizer::floatToInteger(const InstructionInfo& info, Type from, Value value)
{
    using enum Opcode;
    const FloatKind kind = from.floatKind();
    if (kind != FloatKind::F32 && kind != FloatKind::F64)
    {
        unsupported(std::format("converting `{}` to `{}` is not supported yet", from.toString(),
                                info.type.toString()));
        return Words(poisonParts(info.type));
    }
    const std::uint32_t width = info.type.intWidth();
    const bool isSigned = info.opcode == FToIS || info.opcode == FToITrapS;
    const bool isTrapping = info.opcode == FToITrapS || info.opcode == FToITrapU;
    const Type wide = Type::floatingPoint(FloatKind::F64);
    if (kind == FloatKind::F32)
    {
        value = builder.convert(FConvert, wide, value);
    }
    // Every limit is a power of two. One that is too large for an `f64` only excludes infinity.
    const auto power = [&](std::uint32_t exponent)
    {
        return exponent > 1023 ? std::numeric_limits<double>::infinity()
                               : std::ldexp(1.0, static_cast<int>(exponent));
    };
    const auto constant = [&](double number) { return result.floatConstant(wide, number); };
    const Value magnitude = builder.unary(FAbs, value);
    Value fits;
    if (isSigned)
    {
        const double limit = power(width - 1);
        fits = builder.compare(FloatPredicate::OrderedLess, magnitude, constant(limit));
        if (std::isfinite(limit))
        {
            fits = builder.bitOr(
                fits, builder.compare(FloatPredicate::OrderedEqual, value, constant(-limit)));
        }
    }
    else
    {
        fits = builder.bitAnd(
            builder.compare(FloatPredicate::OrderedGreater, value, constant(-1.0)),
            builder.compare(FloatPredicate::OrderedLess, value, constant(power(width))));
    }
    if (isTrapping)
    {
        const Value checked =
            builder.select(fits, constant(0.0), constant(std::numeric_limits<double>::quiet_NaN()));
        builder.convert(FToITrapS, Type::integer(32), checked);
    }
    const std::size_t count = WordMath::wordCount(width);
    const Value memory = scratch.take(count * 8);
    const Value arguments[] = {builder.select(fits, magnitude, constant(0.0)), memory,
                               math.number(static_cast<std::int64_t>(count))};
    math.callRuntime(RuntimeFunction::F64ToWords, arguments);
    Words words = math.narrow(math.loadWords(memory, count), width);
    const Value isNegative = builder.compare(FloatPredicate::OrderedLess, value, constant(0.0));
    if (isSigned)
    {
        words = math.select(isNegative, math.negate(words, width), words);
    }
    if (isTrapping)
    {
        return words;
    }
    const Signedness signedness = isSigned ? Signedness::Signed : Signedness::Unsigned;
    const Value isNumber = builder.compare(FloatPredicate::Ordered, value, value);
    const Words nearest =
        math.select(isNegative, math.constant(WideInt::smallest(width, signedness)),
                    math.constant(WideInt::largest(width, signedness)));
    return math.select(fits, words, math.select(isNumber, nearest, math.constant(width, 0)));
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
    storeResults(Parts(all), memory);
    const Value last = math.number(static_cast<std::int64_t>(type.laneCount()) - 1);
    const Value inside = builder.binary(Opcode::MinU, single(index), last);
    define(target,
           loadResults(partTypes(type.element()), builder.pointerAdd(memory, inside, count * 8)));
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
    if (bits <= 64 && std::has_single_bit(bits))
    {
        return loadScalar(element, address, alignment, flags);
    }
    return fromInteger(element, math.narrow(loadBits(address, bits, alignment, flags), bits));
}

void FunctionLegalizer::storeLane(Type element, const Words& value, Value address,
                                  std::uint64_t alignment, Flags flags)
{
    const std::uint32_t bits = bitsOf(element);
    if (bits <= 64 && std::has_single_bit(bits))
    {
        storeScalar(element, value, address, alignment, flags);
        return;
    }
    storeBits(math.widen(toInteger(element, value), bits, Signedness::Unsigned), address, bits,
              alignment, flags);
}

void FunctionLegalizer::lowerLoad(Instruction instruction)
{
    const InstructionInfo& info = source.info(instruction);
    const Value address = single(source.operands(instruction)[0]);
    const Value target = source.result(instruction);
    if (!info.type.isVector())
    {
        define(target, loadScalar(info.type, address, info.alignment(), info.flags));
        return;
    }
    const Type element = info.type.element();
    const std::uint64_t bits = bitsOf(element);
    const std::uint64_t count = info.type.laneCount();
    if (bits % 8 != 0)
    {
        // Poison in one lane must not reach the others.
        define(target,
               unpack(loadBits(address, bits * count, info.alignment(), info.flags | Flag::Frozen),
                      info.type));
        return;
    }
    Parts values;
    for (std::uint64_t index = 0; index < count; ++index)
    {
        const std::uint64_t offset = index * bits / 8;
        values.append(loadLane(element, offsetBy(address, offset),
                               alignmentAt(info.alignment(), offset), info.flags));
    }
    define(target, values);
}

void FunctionLegalizer::lowerStore(Instruction instruction)
{
    const InstructionInfo& info = source.info(instruction);
    const Value value = source.operands(instruction)[0];
    const Value address = single(source.operands(instruction)[1]);
    if (!info.type.isVector())
    {
        storeScalar(info.type, lane(value, 0), address, info.alignment(), info.flags);
        return;
    }
    const Type element = info.type.element();
    const std::uint64_t bits = bitsOf(element);
    const std::uint64_t count = info.type.laneCount();
    if (bits % 8 != 0)
    {
        storeBits(pack(value), address, bits * count, info.alignment(), info.flags);
        return;
    }
    for (std::uint32_t index = 0; index < count; ++index)
    {
        const std::uint64_t offset = index * bits / 8;
        storeLane(element, lane(value, index), offsetBy(address, offset),
                  alignmentAt(info.alignment(), offset), info.flags);
    }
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
