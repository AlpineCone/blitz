#include "codegen/floatMath.hpp"

#include <limits>

namespace blitz::codegen
{

using lil::FloatPredicate;
using lil::IntPredicate;

namespace
{

// The answers of the runtime library for which the predicate holds.
std::int64_t acceptedOrders(FloatPredicate predicate)
{
    constexpr std::int64_t less = 1;
    constexpr std::int64_t equal = 2;
    constexpr std::int64_t greater = 4;
    constexpr std::int64_t unordered = 8;
    switch (predicate)
    {
    case FloatPredicate::OrderedEqual:
        return equal;
    case FloatPredicate::OrderedNotEqual:
        return less | greater;
    case FloatPredicate::OrderedLess:
        return less;
    case FloatPredicate::OrderedLessEqual:
        return less | equal;
    case FloatPredicate::OrderedGreater:
        return greater;
    case FloatPredicate::OrderedGreaterEqual:
        return greater | equal;
    case FloatPredicate::Ordered:
        return less | equal | greater;
    case FloatPredicate::Unordered:
        return unordered;
    case FloatPredicate::UnorderedEqual:
        return unordered | equal;
    case FloatPredicate::UnorderedNotEqual:
        return unordered | less | greater;
    case FloatPredicate::UnorderedLess:
        return unordered | less;
    case FloatPredicate::UnorderedLessEqual:
        return unordered | less | equal;
    case FloatPredicate::UnorderedGreater:
        return unordered | greater;
    case FloatPredicate::UnorderedGreaterEqual:
        return unordered | greater | equal;
    }
    return 0;
}

} // namespace

Words FloatMath::toBits(Type type, const Words& value)
{
    return isSoftFloat(type) ? value
                             : Words{builder.convert(Opcode::Bitcast, bitsType(type), value[0])};
}

Words FloatMath::fromBits(Type type, const Words& bits)
{
    return isSoftFloat(type) ? bits : Words{builder.convert(Opcode::Bitcast, type, bits[0])};
}

Words FloatMath::widened(Type type, const Words& value)
{
    return math.resize(toBits(type, value), bitsType(type).intWidth(), 128, Signedness::Unsigned);
}

Words FloatMath::narrowed(Type type, const Words& bits)
{
    return fromBits(type, math.resize(bits, 128, bitsType(type).intWidth(), Signedness::Unsigned));
}

Words FloatMath::call(RuntimeFunction callee, std::initializer_list<Value> first,
                      std::initializer_list<const Words*> floats, std::initializer_list<Value> rest)
{
    SmallVector<Value, 8> arguments;
    arguments.append({first.begin(), first.size()});
    for (const Words* const value : floats)
    {
        arguments.append(*value);
    }
    arguments.append({rest.begin(), rest.size()});
    Words results;
    for (const Value value : math.callRuntime(callee, arguments))
    {
        results.push(value);
    }
    return results;
}

lil::Value FloatMath::compare(FloatPredicate predicate, Type type, const Words& left,
                              const Words& right)
{
    const Words a = widened(type, left);
    const Words b = widened(type, right);
    const Value order = call(RuntimeFunction::FloatCompare, {kindOf(type)}, {&a, &b})[0];
    return builder.compare(IntPredicate::NotEqual,
                           builder.bitAnd(order, math.number(acceptedOrders(predicate))),
                           math.number(0));
}

Words FloatMath::changeSign(const lil::InstructionInfo& info, Type type,
                            std::span<const Words> operands)
{
    // Only the last word has a sign.
    Words bits = toBits(type, operands[0]);
    const Type top = function.type(bits.back());
    const Value sign =
        function.intConstant(top, WideInt::smallest(top.intWidth(), Signedness::Signed));
    const Value others =
        function.intConstant(top, WideInt::largest(top.intWidth(), Signedness::Signed));
    if (info.opcode == Opcode::FNeg)
    {
        bits.back() = builder.bitXor(bits.back(), sign);
        return fromBits(type, bits);
    }
    bits.back() = builder.bitAnd(bits.back(), others);
    if (info.opcode == Opcode::FCopySign)
    {
        const Value other = toBits(type, operands[1]).back();
        bits.back() = builder.bitOr(bits.back(), builder.bitAnd(other, sign));
    }
    return fromBits(type, bits);
}

Words FloatMath::apply(const lil::InstructionInfo& info, Type type, std::span<const Words> operands)
{
    using enum Opcode;
    const Value kind = kindOf(type);
    switch (info.opcode)
    {
    case FNeg:
    case FAbs:
    case FCopySign:
        return changeSign(info, type, operands);
    case FCompare:
        return {compare(info.detailAs<FloatPredicate>(), type, operands[0], operands[1])};
    case Fma:
    {
        const Value memory = scratch.take(48);
        for (std::size_t index = 0; index < 3; ++index)
        {
            const Words value = widened(type, operands[index]);
            math.storeWords(value, math.wordAt(memory, 2 * index));
        }
        return narrowed(type, call(RuntimeFunction::FloatMultiplyAdd, {kind, memory}, {}));
    }
    default:
        break;
    }
    const Words a = widened(type, operands[0]);
    switch (info.opcode)
    {
    case FSqrt:
        return narrowed(type, call(RuntimeFunction::FloatSquareRoot, {kind}, {&a}));
    case FRound:
        return narrowed(
            type, call(RuntimeFunction::FloatRound, {kind}, {&a}, {math.number(info.detail)}));
    case FClass:
    {
        const Value found = call(RuntimeFunction::FloatClass, {kind}, {&a})[0];
        const Value wanted = math.number(static_cast<std::int64_t>(info.immediate));
        return {
            builder.compare(IntPredicate::NotEqual, builder.bitAnd(found, wanted), math.number(0))};
    }
    default:
        break;
    }
    Words b = widened(type, operands[1]);
    const auto two = [&](RuntimeFunction callee)
    { return narrowed(type, call(callee, {kind}, {&a, &b})); };
    const auto limit = [&](bool wantsLarger, bool prefersNumbers)
    {
        return narrowed(type, call(RuntimeFunction::FloatLimit, {kind}, {&a, &b},
                                   {math.number(static_cast<std::int64_t>(wantsLarger)),
                                    math.number(static_cast<std::int64_t>(prefersNumbers))}));
    };
    switch (info.opcode)
    {
    case FSub:
    {
        // The opposite of a number that is not one does not matter.
        const Words opposite[] = {operands[1]};
        b = widened(type, changeSign({.opcode = FNeg}, type, opposite));
        return two(RuntimeFunction::FloatAdd);
    }
    case FAdd:
        return two(RuntimeFunction::FloatAdd);
    case FMul:
        return two(RuntimeFunction::FloatMultiply);
    case FDiv:
        return two(RuntimeFunction::FloatDivide);
    case FRem:
        return two(RuntimeFunction::FloatRemainder);
    case FMin:
        return limit(false, false);
    case FMax:
        return limit(true, false);
    case FMinNum:
        return limit(false, true);
    case FMaxNum:
        return limit(true, true);
    default:
        fatalError("not an operation on floats");
    }
}

Words FloatMath::convert(Type from, Type to, const Words& value)
{
    const Words bits = widened(from, value);
    return narrowed(to, call(RuntimeFunction::FloatConvert, {kindOf(from), kindOf(to)}, {&bits}));
}

Words FloatMath::fromInteger(Type from, Type to, const Words& value, Signedness signedness)
{
    const std::uint32_t width = from.intWidth();
    Words words = math.widen(value, width, signedness);
    Value isNegative = math.number(0);
    if (signedness == Signedness::Signed)
    {
        isNegative =
            builder.convert(Opcode::ZExt, Type::integer(64), math.isNegative(value, width));
        words = math.absolute(words);
    }
    const Value memory = math.spill(words, 64, Signedness::Unsigned);
    const Value count = math.number(static_cast<std::int64_t>(words.size()));
    return narrowed(
        to, call(RuntimeFunction::FloatFromWords, {kindOf(to), memory, count, isNegative}, {}));
}

Words FloatMath::toInteger(const lil::InstructionInfo& info, Type from, const Words& value)
{
    using enum Opcode;
    const std::uint32_t width = info.type.intWidth();
    const bool isSigned = info.opcode == FToIS || info.opcode == FToITrapS;
    const std::size_t count = WordMath::wordCount(width);
    const Value memory = scratch.take(count * 8);
    const Words bits = widened(from, value);
    const Value fits =
        call(RuntimeFunction::FloatToWords, {kindOf(from)}, {&bits},
             {memory, math.number(width), math.number(static_cast<std::int64_t>(isSigned))})[0];
    if (info.opcode == FToITrapS || info.opcode == FToITrapU)
    {
        // Converting something that is not a number traps for the right reason.
        const Type single = Type::floatingPoint(FloatKind::F32);
        const Value nan = function.floatConstant(single, std::numeric_limits<double>::quiet_NaN());
        builder.convert(FToITrapS, Type::integer(32),
                        builder.select(fits, function.floatConstant(single, 0.0), nan));
    }
    return math.narrow(math.loadWords(memory, count), width);
}

} // namespace blitz::codegen
