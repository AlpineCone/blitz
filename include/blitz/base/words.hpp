#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>

// Arithmetic on numbers stored as 64-bit words, least significant word first.
// These are the building blocks of WideInt, FloatValue and NaturalNumber.
namespace blitz::words
{

using Word = std::uint64_t;
inline constexpr unsigned WordBits = 64;

struct WideProduct
{
    Word low;
    Word high;
};

constexpr WideProduct multiplyWide(Word left, Word right)
{
    const Word mask = 0xffffffff;
    const Word lowLow = (left & mask) * (right & mask);
    const Word lowHigh = (left & mask) * (right >> 32);
    const Word highLow = (left >> 32) * (right & mask);
    const Word highHigh = (left >> 32) * (right >> 32);
    const Word middle = (lowLow >> 32) + (lowHigh & mask) + (highLow & mask);
    return {.low = (middle << 32) | (lowLow & mask),
            .high = highHigh + (lowHigh >> 32) + (highLow >> 32) + (middle >> 32)};
}

// Both return the carry or borrow out. `right` may be shorter than `target`.
bool add(std::span<Word> target, std::span<const Word> right, bool carry = false);
bool subtract(std::span<Word> target, std::span<const Word> right, bool borrow = false);

// target = target * factor + addend. Returns the word that did not fit.
Word multiplyAdd(std::span<Word> target, Word factor, Word addend);

// Keeps the lowest target.size() words. The target must not overlap the inputs.
void multiply(std::span<Word> target, std::span<const Word> left, std::span<const Word> right);

// Divides in place and returns the remainder.
Word divideSmall(std::span<Word> target, Word divisor);

// The quotient has as many words as the numerator and the remainder as many as the divisor.
// The outputs must not overlap the inputs. The divisor must not be zero.
void divide(std::span<Word> quotient, std::span<Word> remainder, std::span<const Word> numerator,
            std::span<const Word> divisor);

// Bits shifted past either end are lost. The amount may exceed the number's size.
void shiftLeft(std::span<Word> target, std::size_t amount);
void shiftRight(std::span<Word> target, std::size_t amount);

// The sizes may differ. Missing words count as zero.
std::strong_ordering compare(std::span<const Word> left, std::span<const Word> right);

[[nodiscard]] bool isZero(std::span<const Word> value);
// The number of bits needed to write the value, which is zero for zero.
[[nodiscard]] std::size_t bitLength(std::span<const Word> value);
[[nodiscard]] bool testBit(std::span<const Word> value, std::size_t bit);
// True if any of the lowest `count` bits is set.
[[nodiscard]] bool anyBitBelow(std::span<const Word> value, std::size_t count);

} // namespace blitz::words
