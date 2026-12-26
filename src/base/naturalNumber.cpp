#include "blitz/base/naturalNumber.hpp"

#include <algorithm>

namespace blitz
{

NaturalNumber::NaturalNumber(std::uint64_t value)
{
    if (value != 0)
    {
        digits.push(value);
    }
}

NaturalNumber::NaturalNumber(std::span<const words::Word> value) : digits(value)
{
    trim();
}

NaturalNumber NaturalNumber::powerOfTen(std::size_t exponent)
{
    // 10^n = 5^n * 2^n, and the power of two is only a shift.
    NaturalNumber result(1);
    NaturalNumber square(5);
    for (std::size_t bits = exponent; bits != 0; bits >>= 1)
    {
        if ((bits & 1) != 0)
        {
            result = result * square;
        }
        if (bits > 1)
        {
            square = square * square;
        }
    }
    result.shiftLeft(exponent);
    return result;
}

void NaturalNumber::multiplyAdd(std::uint64_t factor, std::uint64_t addend)
{
    const words::Word carry = words::multiplyAdd(digits, factor, addend);
    if (carry != 0)
    {
        digits.push(carry);
    }
    trim();
}

void NaturalNumber::shiftLeft(std::size_t amount)
{
    if (isZero())
    {
        return;
    }
    digits.resize((bitLength() + amount + words::WordBits - 1) / words::WordBits);
    words::shiftLeft(digits, amount);
}

NaturalNumber NaturalNumber::divide(const NaturalNumber& divisor)
{
    NaturalNumber quotient;
    NaturalNumber remainder;
    quotient.digits.resize(digits.size());
    remainder.digits.resize(divisor.digits.size());
    words::divide(quotient.digits, remainder.digits, digits, divisor.digits);
    quotient.trim();
    remainder.trim();
    *this = std::move(remainder);
    return quotient;
}

NaturalNumber& NaturalNumber::operator+=(const NaturalNumber& other)
{
    digits.resize(std::max(digits.size(), other.digits.size()) + 1);
    words::add(digits, other.digits);
    trim();
    return *this;
}

NaturalNumber& NaturalNumber::operator-=(const NaturalNumber& other)
{
    check(*this >= other, "a natural number cannot be negative");
    words::subtract(digits, other.digits);
    trim();
    return *this;
}

NaturalNumber operator*(const NaturalNumber& left, const NaturalNumber& right)
{
    NaturalNumber result;
    result.digits.resize(left.digits.size() + right.digits.size());
    words::multiply(result.digits, left.digits, right.digits);
    result.trim();
    return result;
}

void NaturalNumber::trim()
{
    while (!digits.empty() && digits.back() == 0)
    {
        digits.pop();
    }
}

} // namespace blitz
