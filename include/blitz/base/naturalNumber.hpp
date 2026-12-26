#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/base/words.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>

namespace blitz
{

// A non-negative integer of any size, used to convert numbers to and from decimal text.
class NaturalNumber
{
public:
    NaturalNumber() = default;
    explicit NaturalNumber(std::uint64_t value);
    explicit NaturalNumber(std::span<const words::Word> value);

    static NaturalNumber powerOfTen(std::size_t exponent);

    [[nodiscard]] bool isZero() const { return digits.empty(); }

    [[nodiscard]] std::size_t bitLength() const { return words::bitLength(digits); }

    [[nodiscard]] std::span<const words::Word> asWords() const { return digits; }

    void multiplyAdd(std::uint64_t factor, std::uint64_t addend);
    void shiftLeft(std::size_t amount);
    // Replaces this number with the remainder and returns the quotient.
    NaturalNumber divide(const NaturalNumber& divisor);

    NaturalNumber& operator+=(const NaturalNumber& other);
    // The other number must not be larger.
    NaturalNumber& operator-=(const NaturalNumber& other);
    friend NaturalNumber operator*(const NaturalNumber& left, const NaturalNumber& right);

    friend std::strong_ordering operator<=>(const NaturalNumber& left, const NaturalNumber& right)
    {
        return words::compare(left.digits, right.digits);
    }

    friend bool operator==(const NaturalNumber& left, const NaturalNumber& right)
    {
        return left.digits == right.digits;
    }

private:
    void trim();

    SmallVector<words::Word, 8> digits; // The last word is never zero.
};

} // namespace blitz
