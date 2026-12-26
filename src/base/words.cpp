#include "blitz/base/words.hpp"

#include "blitz/base/assert.hpp"
#include "blitz/base/smallVector.hpp"

#include <algorithm>
#include <bit>
#include <ranges>

namespace blitz::words
{
namespace
{

// Divides high:low by a divisor whose top bit is set. `high` must be below the divisor.
// Works on 32-bit halves, so it needs no 128-bit arithmetic from the compiler.
Word divideTwoWords(Word high, Word low, Word divisor, Word& remainder)
{
    const Word divisorHigh = divisor >> 32;
    const Word divisorLow = divisor & 0xffffffff;

    const auto step = [&](Word partial, Word nextHalf, Word& rest)
    {
        Word digit = partial / divisorHigh;
        Word left = partial - digit * divisorHigh;
        while ((digit >> 32) != 0 || digit * divisorLow > ((left << 32) | nextHalf))
        {
            --digit;
            left += divisorHigh;
            if ((left >> 32) != 0)
            {
                break;
            }
        }
        rest = ((partial << 32) | nextHalf) - digit * divisor;
        return digit;
    };

    Word rest = 0;
    const Word upper = step(high, low >> 32, rest);
    const Word lower = step(rest, low & 0xffffffff, remainder);
    return (upper << 32) + lower;
}

} // namespace

bool add(std::span<Word> target, std::span<const Word> right, bool carry)
{
    for (std::size_t index = 0; index < target.size(); ++index)
    {
        const Word addend = index < right.size() ? right[index] : 0;
        const Word partial = target[index] + addend;
        const Word sum = partial + Word{carry};
        carry = partial < addend || sum < partial;
        target[index] = sum;
    }
    return carry;
}

bool subtract(std::span<Word> target, std::span<const Word> right, bool borrow)
{
    for (std::size_t index = 0; index < target.size(); ++index)
    {
        const Word subtrahend = index < right.size() ? right[index] : 0;
        const Word partial = target[index] - subtrahend;
        const Word difference = partial - Word{borrow};
        borrow = target[index] < subtrahend || partial < Word{borrow};
        target[index] = difference;
    }
    return borrow;
}

Word multiplyAdd(std::span<Word> target, Word factor, Word addend)
{
    for (Word& word : target)
    {
        const auto [low, high] = multiplyWide(word, factor);
        word = low + addend;
        addend = high + Word{word < low};
    }
    return addend;
}

void multiply(std::span<Word> target, std::span<const Word> left, std::span<const Word> right)
{
    std::ranges::fill(target, 0);
    for (std::size_t outer = 0; outer < std::min(left.size(), target.size()); ++outer)
    {
        if (left[outer] == 0)
        {
            continue;
        }
        Word carry = 0;
        const std::size_t count = std::min(right.size(), target.size() - outer);
        for (std::size_t inner = 0; inner < count; ++inner)
        {
            const auto [low, high] = multiplyWide(left[outer], right[inner]);
            Word& place = target[outer + inner];
            const Word partial = low + carry;
            carry = high + Word{partial < low};
            place += partial;
            carry += Word{place < partial};
        }
        if (outer + count < target.size())
        {
            target[outer + count] = carry;
        }
    }
}

Word divideSmall(std::span<Word> target, Word divisor)
{
    check(divisor != 0, "division by zero");
    const int shift = std::countl_zero(divisor);
    const Word normalized = divisor << shift;
    Word remainder = 0; // Kept shifted left by `shift`.
    for (Word& word : target | std::views::reverse)
    {
        const Word high = remainder | (shift == 0 ? 0 : word >> (64 - shift));
        word = divideTwoWords(high, word << shift, normalized, remainder);
    }
    return remainder >> shift;
}

void divide(std::span<Word> quotient, std::span<Word> remainder, std::span<const Word> numerator,
            std::span<const Word> divisor)
{
    check(!isZero(divisor), "division by zero");
    check(quotient.size() == numerator.size() && remainder.size() == divisor.size(),
          "wrong output size for a division");
    std::ranges::fill(remainder, 0);

    const std::size_t divisorSize = (bitLength(divisor) + WordBits - 1) / WordBits;
    if (divisorSize == 1)
    {
        std::ranges::copy(numerator, quotient.begin());
        remainder[0] = divideSmall(quotient, divisor[0]);
        return;
    }
    std::ranges::fill(quotient, 0);
    if (compare(numerator, divisor) < 0)
    {
        std::ranges::copy(numerator.first(std::min(numerator.size(), divisorSize)),
                          remainder.begin());
        return;
    }

    // Knuth, The Art of Computer Programming, volume 2, algorithm 4.3.1 D.
    const auto shift = static_cast<std::size_t>(std::countl_zero(divisor[divisorSize - 1]));
    SmallVector<Word, 16> normalized(divisor.first(divisorSize));
    shiftLeft(normalized, shift);
    SmallVector<Word, 32> rest(numerator);
    rest.push(0);
    shiftLeft(rest, shift);

    const Word top = normalized[divisorSize - 1];
    const Word second = normalized[divisorSize - 2];
    for (std::size_t position = rest.size() - divisorSize; position-- > 0;)
    {
        const std::span<Word> window(rest.data() + position, divisorSize + 1);
        const Word high = window[divisorSize];
        const Word middle = window[divisorSize - 1];
        const Word low = window[divisorSize - 2];

        // The estimate is at most two too large, and after the correction at most one.
        Word digit = ~Word{0};
        Word partial = 0;
        bool partialFits = true;
        if (high < top)
        {
            digit = divideTwoWords(high, middle, top, partial);
        }
        else
        {
            partial = middle + top;
            partialFits = partial >= top;
        }
        while (partialFits)
        {
            const WideProduct product = multiplyWide(digit, second);
            if (product.high < partial || (product.high == partial && product.low <= low))
            {
                break;
            }
            --digit;
            partial += top;
            partialFits = partial >= top;
        }

        Word carry = 0;
        bool borrow = false;
        for (std::size_t index = 0; index < divisorSize; ++index)
        {
            const WideProduct product = multiplyWide(digit, normalized[index]);
            const Word subtrahend = product.low + carry;
            carry = product.high + Word{subtrahend < carry};
            borrow = subtract(window.subspan(index, 1), {&subtrahend, 1}, borrow);
        }
        borrow = subtract(window.subspan(divisorSize, 1), {&carry, 1}, borrow);
        if (borrow)
        {
            --digit;
            window[divisorSize] += Word{add(window.first(divisorSize), normalized)};
        }
        quotient[position] = digit;
    }
    shiftRight(rest, shift);
    std::copy_n(rest.begin(), divisorSize, remainder.begin());
}

void shiftLeft(std::span<Word> target, std::size_t amount)
{
    const std::size_t wordShift = std::min(amount / WordBits, target.size());
    const std::size_t bitShift = amount % WordBits;
    for (std::size_t index = target.size(); index-- > 0;)
    {
        Word value = 0;
        if (index >= wordShift)
        {
            value = target[index - wordShift] << bitShift;
            if (bitShift != 0 && index > wordShift)
            {
                value |= target[index - wordShift - 1] >> (WordBits - bitShift);
            }
        }
        target[index] = value;
    }
}

void shiftRight(std::span<Word> target, std::size_t amount)
{
    const std::size_t wordShift = std::min(amount / WordBits, target.size());
    const std::size_t bitShift = amount % WordBits;
    for (std::size_t index = 0; index < target.size(); ++index)
    {
        Word value = 0;
        if (index + wordShift < target.size())
        {
            value = target[index + wordShift] >> bitShift;
            if (bitShift != 0 && index + wordShift + 1 < target.size())
            {
                value |= target[index + wordShift + 1] << (WordBits - bitShift);
            }
        }
        target[index] = value;
    }
}

std::strong_ordering compare(std::span<const Word> left, std::span<const Word> right)
{
    for (std::size_t index = std::max(left.size(), right.size()); index-- > 0;)
    {
        const Word leftWord = index < left.size() ? left[index] : 0;
        const Word rightWord = index < right.size() ? right[index] : 0;
        if (leftWord != rightWord)
        {
            return leftWord <=> rightWord;
        }
    }
    return std::strong_ordering::equal;
}

bool isZero(std::span<const Word> value)
{
    return std::ranges::all_of(value, [](Word word) { return word == 0; });
}

std::size_t bitLength(std::span<const Word> value)
{
    for (std::size_t index = value.size(); index-- > 0;)
    {
        if (value[index] != 0)
        {
            return index * WordBits + static_cast<std::size_t>(std::bit_width(value[index]));
        }
    }
    return 0;
}

bool testBit(std::span<const Word> value, std::size_t bit)
{
    const std::size_t index = bit / WordBits;
    return index < value.size() && ((value[index] >> (bit % WordBits)) & 1) != 0;
}

bool anyBitBelow(std::span<const Word> value, std::size_t count)
{
    const std::size_t whole = std::min(count / WordBits, value.size());
    if (!isZero(value.first(whole)))
    {
        return true;
    }
    const std::size_t rest = count % WordBits;
    return whole < value.size() && rest != 0 && (value[whole] << (WordBits - rest)) != 0;
}

} // namespace blitz::words
