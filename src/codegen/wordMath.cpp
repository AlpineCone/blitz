#include "codegen/wordMath.hpp"

#include <algorithm>
#include <bit>
#include <utility>

namespace blitz::codegen
{

using lil::CallingConvention;
using lil::Flag;
using lil::IntPredicate;

// Memory

lil::Value ScratchMemory::take(std::uint64_t size)
{
    // Few sizes make it likely that a slot fits again.
    const std::uint64_t rounded = std::bit_ceil(std::max<std::uint64_t>(size, 16));
    for (Slot& slot : slots)
    {
        if (!slot.isTaken && slot.size == rounded)
        {
            slot.isTaken = true;
            return slot.address;
        }
    }
    slots.push_back({.address = function.addSlot(rounded, 16), .size = rounded, .isTaken = true});
    return slots.back().address;
}

void ScratchMemory::releaseAll()
{
    for (Slot& slot : slots)
    {
        slot.isTaken = false;
    }
}

WordMath::Value WordMath::spill(const Words& value, std::uint32_t width, Signedness signedness)
{
    const Value address = scratch.take(value.size() * 8);
    storeWords(widen(value, width, signedness), address);
    return address;
}

lil::Value WordMath::wordAt(Value address, std::size_t index)
{
    return index == 0 ? address
                      : builder.pointerAdd(address, number(static_cast<std::int64_t>(index * 8)));
}

Words WordMath::loadWords(Value address, std::size_t count)
{
    Words words;
    for (std::size_t index = 0; index < count; ++index)
    {
        words.push(builder.load(Type::integer(64), wordAt(address, index)));
    }
    return words;
}

void WordMath::storeWords(std::span<const Value> words, Value address)
{
    for (std::size_t index = 0; index < words.size(); ++index)
    {
        builder.store(words[index], wordAt(address, index));
    }
}

// Basic steps

Words WordMath::constant(const WideInt& value)
{
    Words words;
    for (std::size_t index = 0; index < value.asWords().size(); ++index)
    {
        const Type type = wordType(value.width(), index);
        words.push(function.intConstant(type, WideInt(type.intWidth(), value.asWords()[index])));
    }
    return words;
}

Words WordMath::zeros(std::size_t count)
{
    Words words;
    for (; count != 0; --count)
    {
        words.push(number(0));
    }
    return words;
}

Words WordMath::fromWord(Value word, std::uint32_t width)
{
    Words words = constant(width, 0);
    words[0] = word;
    return words;
}

Words WordMath::narrow(Words words, std::uint32_t width)
{
    const std::size_t count = wordCount(width);
    words.truncate(count);
    if (const Type type = wordType(width, count - 1); type != Type::integer(64))
    {
        words.back() = builder.convert(Opcode::Trunc, type, words.back());
    }
    return words;
}

Words WordMath::widen(Words value, std::uint32_t width, Signedness signedness)
{
    if (width % 64 != 0)
    {
        const Opcode opcode = signedness == Signedness::Signed ? Opcode::SExt : Opcode::ZExt;
        value.back() = builder.convert(opcode, Type::integer(64), value.back());
    }
    return value;
}

Words WordMath::resize(const Words& value, std::uint32_t width, std::uint32_t newWidth,
                       Signedness signedness)
{
    if (newWidth <= width)
    {
        // The last word of the result may be wider than needed, but never narrower.
        Words words = value;
        words.truncate(wordCount(newWidth));
        const Type type = wordType(newWidth, words.size() - 1);
        if (function.type(words.back()) != type)
        {
            words.back() = builder.convert(Opcode::Trunc, type, words.back());
        }
        return words;
    }
    if (wordCount(width) == wordCount(newWidth))
    {
        Words words = value;
        const Opcode opcode = signedness == Signedness::Signed ? Opcode::SExt : Opcode::ZExt;
        words.back() = builder.convert(opcode, wordType(newWidth, words.size() - 1), words.back());
        return words;
    }
    Words words = widen(value, width, signedness);
    const Value fill = signedness == Signedness::Signed
                           ? builder.binary(Opcode::ShrS, words.back(), number(63))
                           : number(0);
    while (words.size() < wordCount(newWidth))
    {
        words.push(fill);
    }
    return narrow(std::move(words), newWidth);
}

WordMath::Value WordMath::choose(Value condition, Value whenTrue, Value whenFalse)
{
    return whenTrue == whenFalse ? whenTrue : builder.select(condition, whenTrue, whenFalse);
}

Words WordMath::select(Value condition, const Words& whenTrue, const Words& whenFalse)
{
    Words words;
    for (std::size_t index = 0; index < whenTrue.size(); ++index)
    {
        words.push(choose(condition, whenTrue[index], whenFalse[index]));
    }
    return words;
}

Words WordMath::bitwise(Opcode opcode, const Words& left, const Words& right)
{
    Words words;
    for (std::size_t index = 0; index < left.size(); ++index)
    {
        words.push(builder.binary(opcode, left[index], right[index]));
    }
    return words;
}

WordMath::Sum WordMath::chain(Opcode opcode, const Words& left, const Words& right, Value carryIn)
{
    Sum sum = {.words = {},
               .carry = carryIn.isValid() ? carryIn : function.intConstant(Type::boolean(), 0)};
    for (std::size_t index = 0; index < left.size(); ++index)
    {
        const auto [word, carry] = builder.chain(opcode, left[index], right[index], sum.carry);
        sum.words.push(word);
        sum.carry = carry;
    }
    return sum;
}

Words WordMath::negate(const Words& value, std::uint32_t width)
{
    return chain(Opcode::SubBorrow, constant(width, 0), value).words;
}

WordMath::Value WordMath::isNegative(const Words& value, std::uint32_t width)
{
    const Type type = wordType(width, value.size() - 1);
    return builder.compare(IntPredicate::LessS, value.back(), function.intConstant(type, 0));
}

WordMath::Value WordMath::signMask(const Words& value, std::uint32_t width)
{
    const Value top = widen({value.back()}, width, Signedness::Signed).back();
    return builder.binary(Opcode::ShrS, top, number(63));
}

Words WordMath::negateIf(Value mask, const Words& words)
{
    Words masks;
    for (std::size_t index = 0; index < words.size(); ++index)
    {
        masks.push(mask);
    }
    return chain(Opcode::SubBorrow, bitwise(Opcode::Xor, words, masks), masks).words;
}

WordMath::Value WordMath::isAnySet(std::span<const Value> words)
{
    Value all = words[0];
    for (const Value word : words.subspan(1))
    {
        all = builder.bitOr(all, word);
    }
    return builder.compare(IntPredicate::NotEqual, all, number(0));
}

void WordMath::trapIf(Value condition)
{
    builder.binary(Opcode::SubTrapU, number(0),
                   builder.convert(Opcode::ZExt, Type::integer(64), condition));
}

WordMath::Value WordMath::compare(IntPredicate predicate, std::uint32_t width, const Words& left,
                                  const Words& right)
{
    switch (predicate)
    {
    case IntPredicate::Equal:
        return flip(compare(IntPredicate::NotEqual, width, left, right));
    case IntPredicate::NotEqual:
        return isAnySet(widen(bitwise(Opcode::Xor, left, right), width, Signedness::Unsigned));
    case IntPredicate::GreaterS:
    case IntPredicate::GreaterU:
        return compare(lil::swapOperands(predicate), width, right, left);
    case IntPredicate::LessEqualS:
    case IntPredicate::LessEqualU:
    case IntPredicate::GreaterEqualS:
    case IntPredicate::GreaterEqualU:
        return flip(compare(lil::negate(predicate), width, left, right));
    case IntPredicate::LessU:
        return chain(Opcode::SubBorrow, left, right).carry;
    case IntPredicate::LessS:
        break;
    }
    // Flipping the signs makes the signed order the same as the unsigned one.
    const Type type = wordType(width, left.size() - 1);
    const Value sign =
        function.intConstant(type, WideInt::smallest(type.intWidth(), Signedness::Signed));
    Words flippedLeft = left;
    Words flippedRight = right;
    flippedLeft.back() = builder.bitXor(left.back(), sign);
    flippedRight.back() = builder.bitXor(right.back(), sign);
    return chain(Opcode::SubBorrow, flippedLeft, flippedRight).carry;
}

// Products and quotients

Words WordMath::product(const Words& left, const Words& right, std::size_t count)
{
    const std::size_t size = left.size();
    const bool isShort = size <= 2 || (size <= 4 && count <= size);
    if (!isShort)
    {
        const Value result = scratch.take(count * 8);
        const Value leftPlace = scratch.take(size * 8);
        const Value rightPlace = scratch.take(size * 8);
        storeWords(left, leftPlace);
        storeWords(right, rightPlace);
        const Value arguments[] = {result, leftPlace, rightPlace,
                                   number(static_cast<std::int64_t>(size)),
                                   number(static_cast<std::int64_t>(count))};
        callRuntime(RuntimeFunction::Multiply, arguments);
        return loadWords(result, count);
    }
    Words sums = zeros(count);
    const Value none = function.intConstant(Type::boolean(), 0);
    for (std::size_t row = 0; row < size; ++row)
    {
        if (isZero(left[row]))
        {
            continue;
        }
        Value carry = number(0);
        for (std::size_t column = 0; column < size && row + column < count; ++column)
        {
            Value& sum = sums[row + column];
            if (isZero(right[column]) && row + column + 1 != count)
            {
                const auto [word, next] = builder.chain(Opcode::AddCarry, sum, carry, none);
                sum = word;
                carry = builder.convert(Opcode::ZExt, Type::integer(64), next);
                continue;
            }
            if (row + column + 1 == count)
            {
                // Nobody needs the upper half.
                sum = builder.add(sum,
                                  builder.add(builder.multiply(left[row], right[column]), carry));
                break;
            }
            const auto [low, high] = builder.binaryPair(Opcode::MulWideU, left[row], right[column]);
            // The largest product leaves room for two more words.
            const auto [first, firstCarry] = builder.chain(Opcode::AddCarry, low, carry, none);
            const Value upper = builder.chain(Opcode::AddCarry, high, number(0), firstCarry).first;
            const auto [second, secondCarry] = builder.chain(Opcode::AddCarry, first, sum, none);
            carry = builder.chain(Opcode::AddCarry, upper, number(0), secondCarry).first;
            sum = second;
        }
        if (row + size < count)
        {
            sums[row + size] = carry;
        }
    }
    return sums;
}

Words WordMath::fullProduct(const Words& left, const Words& right, std::uint32_t width,
                            Signedness signedness)
{
    const std::size_t count = left.size();
    const Words wideLeft = widen(left, width, signedness);
    const Words wideRight = widen(right, width, signedness);
    Words words = product(wideLeft, wideRight, 2 * count);
    if (signedness == Signedness::Unsigned)
    {
        return words;
    }
    // Reading a negative number as unsigned adds 2^n to it, which adds the other operand to
    // the upper half of the product.
    Words upper;
    upper.append(std::span<const Value>(words).subspan(count));
    const auto correct = [&](const Words& value, const Words& other)
    {
        const Value mask = builder.binary(Opcode::ShrS, value.back(), number(63));
        Words part;
        for (const Value word : other)
        {
            part.push(builder.bitAnd(word, mask));
        }
        upper = chain(Opcode::SubBorrow, upper, part).words;
    };
    correct(wideLeft, wideRight);
    correct(wideRight, wideLeft);
    words.truncate(count);
    words.append(upper);
    return words;
}

WordMath::Value WordMath::signedOverflow(bool isAddition, const Words& left, const Words& right,
                                         const Words& sum)
{
    // An addition overflows if both operands have a sign that the result does not have. For a
    // subtraction, the signs of the operands differ.
    const Value changed = builder.bitXor(left.back(), sum.back());
    const Value other = isAddition ? builder.bitXor(right.back(), sum.back())
                                   : builder.bitXor(left.back(), right.back());
    const Value both = builder.bitAnd(changed, other);
    return builder.compare(IntPredicate::LessS, both, function.intConstant(function.type(both), 0));
}

WordMath::Sum WordMath::overflowing(Opcode opcode, const Words& left, const Words& right,
                                    std::uint32_t width)
{
    using enum Opcode;
    switch (opcode)
    {
    case AddOverflowU:
        return chain(AddCarry, left, right);
    case SubOverflowU:
        return chain(SubBorrow, left, right);
    case AddOverflowS:
    case SubOverflowS:
    {
        const bool isAddition = opcode == AddOverflowS;
        Sum sum = chain(isAddition ? AddCarry : SubBorrow, left, right);
        sum.carry = signedOverflow(isAddition, left, right, sum.words);
        return sum;
    }
    default:
        break;
    }
    // The product fits if its other bits only repeat the sign, or are zero.
    const Signedness signedness =
        opcode == MulOverflowS ? Signedness::Signed : Signedness::Unsigned;
    const Words whole = fullProduct(left, right, width, signedness);
    const Words result = narrow(whole, width);
    const Words expected =
        resize(result, width, static_cast<std::uint32_t>(whole.size()) * 64, signedness);
    Words differences;
    for (std::size_t index = left.size() - (width % 64 != 0 ? 1 : 0); index < whole.size(); ++index)
    {
        differences.push(isZero(expected[index]) ? whole[index]
                                                 : builder.bitXor(whole[index], expected[index]));
    }
    return {.words = result, .carry = isAnySet(differences)};
}

Words WordMath::saturating(Opcode opcode, const Words& left, const Words& right,
                           std::uint32_t width)
{
    using enum Opcode;
    const auto limit = [&](const WideInt& value) { return constant(value); };
    const WideInt smallest = WideInt::smallest(width, Signedness::Signed);
    const WideInt largest = WideInt::largest(width, Signedness::Signed);
    switch (opcode)
    {
    case AddSatU:
    case MulSatU:
    {
        const Sum sum =
            overflowing(opcode == AddSatU ? AddOverflowU : MulOverflowU, left, right, width);
        return select(sum.carry, limit(WideInt::allOnes(width)), sum.words);
    }
    case SubSatU:
    {
        const Sum sum = overflowing(SubOverflowU, left, right, width);
        return select(sum.carry, limit(WideInt::zero(width)), sum.words);
    }
    default:
        break;
    }
    const Sum sum = overflowing(opcode == AddSatS   ? AddOverflowS
                                : opcode == SubSatS ? SubOverflowS
                                                    : MulOverflowS,
                                left, right, width);
    // A sum or difference overflows in the direction of the left operand.
    const Words signs =
        opcode == MulSatS ? Words{builder.bitXor(left.back(), right.back())} : Words{left.back()};
    const Words nearest =
        select(isNegative(signs, width - 64 * (static_cast<std::uint32_t>(left.size()) - 1)),
               limit(smallest), limit(largest));
    return select(sum.carry, nearest, sum.words);
}

Words WordMath::divide(Opcode opcode, const Words& left, const Words& right, std::uint32_t width,
                       lil::Flags flags)
{
    const bool isSigned = opcode == Opcode::DivS || opcode == Opcode::RemS;
    const bool isQuotient = opcode == Opcode::DivS || opcode == Opcode::DivU;
    if (opcode == Opcode::DivS && !flags.has(Flag::Unchecked))
    {
        const Words smallest = constant(WideInt::smallest(width, Signedness::Signed));
        trapIf(builder.bitAnd(compare(IntPredicate::Equal, width, left, smallest),
                              compare(IntPredicate::Equal, width, right, constant(width, -1))));
    }
    const Signedness signedness = isSigned ? Signedness::Signed : Signedness::Unsigned;
    Words dividend = widen(left, width, signedness);
    Words divisor = widen(right, width, signedness);
    Value resultSign;
    if (isSigned)
    {
        const Value leftSign = signMask(dividend, 64);
        const Value rightSign = signMask(divisor, 64);
        dividend = negateIf(leftSign, dividend);
        divisor = negateIf(rightSign, divisor);
        resultSign = isQuotient ? builder.bitXor(leftSign, rightSign) : leftSign;
    }
    Words result;
    if (dividend.size() == 2)
    {
        const Value arguments[] = {dividend[0], dividend[1], divisor[0], divisor[1]};
        for (const Value word :
             callRuntime(isQuotient ? RuntimeFunction::Divide128 : RuntimeFunction::Remainder128,
                         arguments))
        {
            result.push(word);
        }
    }
    else
    {
        const std::size_t count = dividend.size();
        const Value quotient = scratch.take(count * 8);
        const Value remainder = scratch.take(count * 8);
        const Value leftPlace = scratch.take(count * 8);
        const Value rightPlace = scratch.take(count * 8);
        storeWords(dividend, leftPlace);
        storeWords(divisor, rightPlace);
        const Value arguments[] = {quotient, remainder, leftPlace, rightPlace,
                                   number(static_cast<std::int64_t>(count))};
        callRuntime(RuntimeFunction::Divide, arguments);
        result = loadWords(isQuotient ? quotient : remainder, count);
    }
    if (isSigned)
    {
        result = negateIf(resultSign, result);
    }
    return narrow(std::move(result), width);
}

// Shifts

Words WordMath::shiftLeft(const Words& words, std::uint32_t amount)
{
    return joined(true, words, zeros(words.size()), number(amount));
}

Words WordMath::shiftRight(const Words& words, std::uint32_t amount, Value fill)
{
    Words high;
    for (std::size_t index = 0; index < words.size(); ++index)
    {
        high.push(fill);
    }
    return joined(false, high, words, number(amount));
}

WordMath::Value WordMath::reduceAmount(const Words& amount, std::uint32_t width, bool isInRange)
{
    const std::size_t count = wordCount(width);
    // Even a wrong amount must not lead outside of the memory that holds the words.
    if (std::has_single_bit(width) || (isInRange && std::has_single_bit(count)))
    {
        const auto mask = static_cast<std::int64_t>(std::bit_ceil(width) - 1);
        return builder.bitAnd(amount[0], number(mask));
    }
    // Each word counts as often as its place says, which is only interesting modulo the width.
    const auto remainder = [&](Value word)
    { return builder.binary(Opcode::RemU, word, number(width), Flag::Unchecked); };
    const Words words = widen(amount, width, Signedness::Unsigned);
    Value sum = remainder(words[0]);
    std::uint64_t place = 1;
    for (std::size_t index = 1; index < count; ++index)
    {
        place = (std::uint64_t{1} << 32) % width * place % width;
        place = (std::uint64_t{1} << 32) % width * place % width;
        if (!isZero(words[index]))
        {
            const Value part =
                builder.multiply(remainder(words[index]), number(static_cast<std::int64_t>(place)));
            sum = remainder(builder.add(sum, part));
        }
    }
    return sum;
}

Words WordMath::joined(bool isLeft, const Words& high, const Words& low, Value amount)
{
    const std::size_t count = low.size();
    const Opcode opcode = isLeft ? Opcode::FunnelL : Opcode::FunnelR;
    Words all = low;
    all.append(high);
    // One word more than the result, from which each pair of neighbors gives a word.
    Words source;
    if (const auto known = function.constantWord(amount))
    {
        const std::size_t skipped = *known / 64;
        const std::size_t first = isLeft ? count - 1 - skipped : skipped;
        source.append(std::span<const Value>(all).subspan(first, count + 1));
        if (*known % 64 == 0)
        {
            Words result;
            result.append(std::span<const Value>(source).subspan(isLeft ? 1 : 0, count));
            return result;
        }
    }
    else if (count == 2)
    {
        const Value skips =
            builder.compare(IntPredicate::NotEqual, builder.bitAnd(amount, number(64)), number(0));
        for (std::size_t index = 0; index <= count; ++index)
        {
            source.push(
                choose(skips, all[index + (isLeft ? 0 : 1)], all[index + (isLeft ? 1 : 0)]));
        }
    }
    else
    {
        const Value memory = scratch.take(all.size() * 8);
        storeWords(all, memory);
        Value first = builder.binary(Opcode::ShrU, amount, number(6));
        if (isLeft)
        {
            first = builder.subtract(number(static_cast<std::int64_t>(count) - 1), first);
        }
        source = loadWords(builder.pointerAdd(memory, first, 8), count + 1);
    }
    Words result;
    for (std::size_t index = 0; index < count; ++index)
    {
        const Value above = source[index + 1];
        const Value below = source[index];
        result.push(isZero(above) && isZero(below) ? above
                                                   : builder.ternary(opcode, above, below, amount));
    }
    return result;
}

Words WordMath::funnel(bool isLeft, std::uint32_t width, const Words& high, const Words& low,
                       Value amount)
{
    if (width % 64 == 0)
    {
        return joined(isLeft, high, low, amount);
    }
    const Words none = zeros(high.size());
    const Value rest = builder.subtract(number(width), amount);
    const Words wideHigh = widen(high, width, Signedness::Unsigned);
    const Words wideLow = widen(low, width, Signedness::Unsigned);
    const Words upper = joined(true, wideHigh, none, isLeft ? amount : rest);
    const Words lower = joined(false, none, wideLow, isLeft ? rest : amount);
    return narrow(bitwise(Opcode::Or, upper, lower), width);
}

Words WordMath::shift(const lil::InstructionInfo& info, std::uint32_t width,
                      std::span<const Words> operands)
{
    using enum Opcode;
    const Value amount = reduceAmount(operands.back(), width, info.flags.has(Flag::InRange));
    const Words& value = operands[0];
    const Words none = zeros(value.size());
    switch (info.opcode)
    {
    case Shl:
        return narrow(joined(true, widen(value, width, Signedness::Unsigned), none, amount), width);
    case ShrU:
        return narrow(joined(false, none, widen(value, width, Signedness::Unsigned), amount),
                      width);
    case ShrS:
    {
        const Words wide = widen(value, width, Signedness::Signed);
        Words fill;
        const Value mask = signMask(wide, 64);
        while (fill.size() < wide.size())
        {
            fill.push(mask);
        }
        return narrow(joined(false, fill, wide, amount), width);
    }
    case RotL:
    case RotR:
        return funnel(info.opcode == RotL, width, value, value, amount);
    default:
        return funnel(info.opcode == FunnelL, width, value, operands[1], amount);
    }
}

// Bits

WordMath::Value WordMath::countOnes(const Words& value, std::uint32_t width)
{
    const Words words = widen(value, width, Signedness::Unsigned);
    Value sum = builder.unary(Opcode::PopCount, words[0]);
    for (std::size_t index = 1; index < words.size(); ++index)
    {
        sum = builder.add(sum, builder.unary(Opcode::PopCount, words[index]));
    }
    return sum;
}

WordMath::Value WordMath::countZeros(bool fromTop, const Words& value)
{
    // Starts at the far end, where a zero word adds all of its bits.
    const Opcode opcode = fromTop ? Opcode::Clz : Opcode::Ctz;
    Value count;
    for (std::size_t step = 0; step < value.size(); ++step)
    {
        const std::size_t index = fromTop ? step : value.size() - 1 - step;
        const Value word = value[index];
        const Type type = function.type(word);
        const auto extend = [&](Value small)
        {
            return type.intWidth() == 64 ? small
                                         : builder.convert(Opcode::ZExt, Type::integer(64), small);
        };
        const Value own = extend(builder.unary(opcode, word));
        if (step == 0)
        {
            count = own;
            continue;
        }
        const Value isSet =
            builder.compare(IntPredicate::NotEqual, word, function.intConstant(type, 0));
        count = builder.select(isSet, own, builder.add(count, number(type.intWidth())));
    }
    return count;
}

Words WordMath::reversed(Opcode opcode, const Words& value, std::uint32_t width)
{
    const Words words = widen(value, width, Signedness::Unsigned);
    Words result;
    for (std::size_t index = words.size(); index-- > 0;)
    {
        result.push(builder.unary(opcode, words[index]));
    }
    // The unused bits are at the bottom now.
    const auto unused = static_cast<std::uint32_t>(words.size() * 64) - width;
    return narrow(unused == 0 ? result : shiftRight(result, unused, number(0)), width);
}

SmallVector<Words, 2> WordMath::apply(const lil::InstructionInfo& info, std::uint32_t width,
                                      std::span<const Words> operands)
{
    using enum Opcode;
    const auto single = [](Words words)
    {
        SmallVector<Words, 2> results;
        results.push(std::move(words));
        return results;
    };
    const auto pair = [](Sum sum)
    {
        SmallVector<Words, 2> results;
        results.push(std::move(sum.words));
        results.push(Words{sum.carry});
        return results;
    };
    const auto trapping = [&](Opcode opcode)
    {
        Sum sum = overflowing(opcode, operands[0], operands[1], width);
        trapIf(sum.carry);
        return single(std::move(sum.words));
    };
    const auto choice = [&](IntPredicate predicate)
    {
        return single(
            select(compare(predicate, width, operands[0], operands[1]), operands[0], operands[1]));
    };
    switch (info.opcode)
    {
    case Add:
        return single(chain(AddCarry, operands[0], operands[1]).words);
    case Sub:
        return single(chain(SubBorrow, operands[0], operands[1]).words);
    case Mul:
        return single(
            narrow(product(widen(operands[0], width, Signedness::Unsigned),
                           widen(operands[1], width, Signedness::Unsigned), operands[0].size()),
                   width));
    case AddTrapS:
        return trapping(AddOverflowS);
    case AddTrapU:
        return trapping(AddOverflowU);
    case SubTrapS:
        return trapping(SubOverflowS);
    case SubTrapU:
        return trapping(SubOverflowU);
    case MulTrapS:
        return trapping(MulOverflowS);
    case MulTrapU:
        return trapping(MulOverflowU);
    case AddSatS:
    case AddSatU:
    case SubSatS:
    case SubSatU:
    case MulSatS:
    case MulSatU:
        return single(saturating(info.opcode, operands[0], operands[1], width));
    case AddOverflowS:
    case AddOverflowU:
    case SubOverflowS:
    case SubOverflowU:
    case MulOverflowS:
    case MulOverflowU:
        return pair(overflowing(info.opcode, operands[0], operands[1], width));
    case AddCarry:
    case SubBorrow:
        return pair(chain(info.opcode, operands[0], operands[1], operands[2][0]));
    case MulWideS:
    case MulWideU:
    {
        const Signedness signedness =
            info.opcode == MulWideS ? Signedness::Signed : Signedness::Unsigned;
        const Words whole = fullProduct(operands[0], operands[1], width, signedness);
        SmallVector<Words, 2> results;
        results.push(narrow(whole, width));
        results.push(narrow(shiftRight(whole, width, number(0)), width));
        return results;
    }
    case DivS:
    case DivU:
    case RemS:
    case RemU:
        return single(divide(info.opcode, operands[0], operands[1], width, info.flags));
    case Abs:
    {
        const Value mask = signMask(operands[0], width);
        return single(narrow(negateIf(mask, widen(operands[0], width, Signedness::Signed)), width));
    }
    case MinS:
        return choice(IntPredicate::LessS);
    case MinU:
        return choice(IntPredicate::LessU);
    case MaxS:
        return choice(IntPredicate::GreaterS);
    case MaxU:
        return choice(IntPredicate::GreaterU);
    case And:
    case Or:
    case Xor:
        return single(bitwise(info.opcode, operands[0], operands[1]));
    case Shl:
    case ShrS:
    case ShrU:
    case RotL:
    case RotR:
    case FunnelL:
    case FunnelR:
        return single(shift(info, width, operands));
    case PopCount:
        return single(fromWord(countOnes(operands[0], width), width));
    case Clz:
    case Ctz:
        return single(fromWord(countZeros(info.opcode == Clz, operands[0]), width));
    case ByteSwap:
    case BitReverse:
        return single(reversed(info.opcode, operands[0], width));
    case Compare:
        return single({compare(info.detailAs<IntPredicate>(), width, operands[0], operands[1])});
    default:
        fatalError("not an operation on integers");
    }
}

} // namespace blitz::codegen
