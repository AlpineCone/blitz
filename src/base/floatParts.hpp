#pragma once

#include "blitz/base/floatValue.hpp"

#include <array>

// The parts of a floating-point number that arithmetic and text conversion share.
namespace blitz::detail
{

// Wide enough for the exact product of two f128 numbers plus the shift that aligns an addend.
using Significand = std::array<words::Word, 8>;

enum class FloatClass : std::uint8_t
{
    Zero,
    Finite,
    Infinity,
    Nan
};

// A finite number equals significand * 2^exponent.
struct FloatParts
{
    FloatClass kind = FloatClass::Zero;
    bool negative = false;
    int exponent = 0;
    Significand significand = {};
};

FloatParts unpack(const FloatValue& value);

// Rounds an exact nonzero number to the format. If `sticky` is set, the exact number lies just
// above the given one, and the significand must have at least two bits more than the format.
FloatResult roundToFormat(FloatKind kind, const FloatParts& parts, RoundingMode rounding,
                          bool sticky = false);

// Copies a number of any size. Bits that do not fit are folded into the lowest bit, which keeps
// later rounding correct.
FloatParts partsFromWords(bool negative, std::span<const words::Word> value, int exponent);

} // namespace blitz::detail
