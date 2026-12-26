#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/wideInt.hpp"
#include "blitz/base/words.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace blitz
{

enum class FloatKind : std::uint8_t
{
    BF16,
    F16,
    F32,
    F64,
    F80,
    F128
};

// How a floating-point type is laid out in bits.
struct FloatFormat
{
    std::string_view name;
    std::uint8_t bits;
    std::uint8_t exponentBits;
    std::uint8_t precision;  // Significant bits, including the leading one.
    bool explicitLeadingBit; // True only for the x87 format, which stores the leading one.

    [[nodiscard]] constexpr int largestExponent() const { return (1 << (exponentBits - 1)) - 1; }

    [[nodiscard]] constexpr int smallestExponent() const { return 1 - largestExponent(); }
};

[[nodiscard]] const FloatFormat& floatFormat(FloatKind kind);

enum class RoundingMode : std::uint8_t
{
    NearestEven,
    NearestAway,
    TowardZero,
    Down,
    Up
};

// The exceptions that IEEE 754 defines. An operation without any flag is exact.
struct FloatFlags
{
    bool invalid = false;
    bool divideByZero = false;
    bool overflow = false;
    bool underflow = false; // The result is inexact and was too small before rounding.
    bool inexact = false;

    [[nodiscard]] bool any() const
    {
        return invalid || divideByZero || overflow || underflow || inexact;
    }

    friend bool operator==(const FloatFlags&, const FloatFlags&) = default;
};

struct FloatResult;
struct FloatToIntResult;

// A floating-point number computed entirely in software, so constant folding gives the same
// result on every host. When an operand is NaN, the first such operand is returned as a quiet
// NaN. Real processors may choose another payload.
class FloatValue
{
public:
    // Positive zero.
    explicit FloatValue(FloatKind kind) : type(kind) {}

    static FloatValue zero(FloatKind kind, bool negative = false);
    static FloatValue infinity(FloatKind kind, bool negative = false);
    static FloatValue quietNan(FloatKind kind);
    static FloatValue largest(FloatKind kind, bool negative = false); // The largest finite value.
    static FloatValue smallestNormal(FloatKind kind);
    static FloatValue smallestSubnormal(FloatKind kind);
    static FloatValue fromBits(FloatKind kind, const WideInt& bits);
    static FloatValue fromHost(float value);
    static FloatValue fromHost(double value);
    static FloatResult fromInt(FloatKind kind, const WideInt& value, Signedness signedness,
                               RoundingMode rounding = RoundingMode::NearestEven);

    // Reads decimal numbers, hexadecimal floats such as 0x1.8p3, `inf` and `nan`. The result is
    // correctly rounded whatever the number of digits.
    static Result<FloatResult> parse(std::string_view text, FloatKind kind,
                                     RoundingMode rounding = RoundingMode::NearestEven);
    // The shortest decimal text that reads back as the same number.
    [[nodiscard]] std::string toString() const;
    // The exact value as a hexadecimal float.
    [[nodiscard]] std::string toHexString() const;

    [[nodiscard]] FloatKind kind() const { return type; }

    [[nodiscard]] const FloatFormat& format() const { return floatFormat(type); }

    [[nodiscard]] WideInt toBits() const { return {format().bits, bits}; }

    [[nodiscard]] double toHostDouble() const; // The value must fit in an f64 without rounding.

    [[nodiscard]] bool isNegative() const; // Also true for negative zero and some NaNs.
    [[nodiscard]] bool isNan() const;
    [[nodiscard]] bool isSignalingNan() const;
    [[nodiscard]] bool isInfinity() const;
    [[nodiscard]] bool isZero() const;

    [[nodiscard]] bool isFinite() const { return !isNan() && !isInfinity(); }

    [[nodiscard]] bool isSubnormal() const;

    // These only change the sign bit, even for NaN.
    [[nodiscard]] FloatValue withSign(bool negative) const;

    [[nodiscard]] FloatValue negated() const { return withSign(!isNegative()); }

    [[nodiscard]] FloatValue absolute() const { return withSign(false); }

    // Both operands must have the same kind.
    [[nodiscard]] FloatResult add(const FloatValue& right,
                                  RoundingMode rounding = RoundingMode::NearestEven) const;
    [[nodiscard]] FloatResult subtract(const FloatValue& right,
                                       RoundingMode rounding = RoundingMode::NearestEven) const;
    [[nodiscard]] FloatResult multiply(const FloatValue& right,
                                       RoundingMode rounding = RoundingMode::NearestEven) const;
    [[nodiscard]] FloatResult divide(const FloatValue& right,
                                     RoundingMode rounding = RoundingMode::NearestEven) const;
    // Like C's fmod: exact, with the sign of this value.
    [[nodiscard]] FloatResult remainder(const FloatValue& right) const;
    // this * factor + addend, rounded once. If the addend is NaN, multiplying zero by infinity is
    // not flagged. IEEE 754 leaves that choice open, and processors differ.
    [[nodiscard]] FloatResult multiplyAdd(const FloatValue& factor, const FloatValue& addend,
                                          RoundingMode rounding = RoundingMode::NearestEven) const;
    [[nodiscard]] FloatResult squareRoot(RoundingMode rounding = RoundingMode::NearestEven) const;
    [[nodiscard]] FloatResult roundToIntegral(RoundingMode rounding) const;

    [[nodiscard]] FloatResult convert(FloatKind target,
                                      RoundingMode rounding = RoundingMode::NearestEven) const;
    // Values out of range give the nearest integer and NaN gives zero, both flagged as invalid.
    [[nodiscard]] FloatToIntResult toInt(std::uint32_t width, Signedness signedness,
                                         RoundingMode rounding = RoundingMode::TowardZero) const;

    // IEEE 754-2019 minimum and maximum: NaN wins, and -0 is below +0.
    [[nodiscard]] FloatResult minimum(const FloatValue& right) const;
    [[nodiscard]] FloatResult maximum(const FloatValue& right) const;
    // The same, except that a number wins over NaN.
    [[nodiscard]] FloatResult minimumNumber(const FloatValue& right) const;
    [[nodiscard]] FloatResult maximumNumber(const FloatValue& right) const;

    // Numeric comparison. Zeros are equal and NaN is unordered.
    [[nodiscard]] std::partial_ordering compare(const FloatValue& right) const;
    // True when the kind and all bits match, so NaN equals itself and the zeros differ.
    friend bool operator==(const FloatValue&, const FloatValue&) = default;

    friend std::uint64_t hashValue(const FloatValue& value)
    {
        return combineHash(combineHash(hashValue(value.type), value.bits[0]), value.bits[1]);
    }

private:
    [[nodiscard]] FloatResult selectOrdered(const FloatValue& right, bool wantSmaller,
                                            bool numberWins) const;

    FloatKind type;
    std::array<words::Word, 2> bits = {};
};

struct FloatResult
{
    FloatValue value;
    FloatFlags flags = {};
};

struct FloatToIntResult
{
    WideInt value;
    FloatFlags flags = {};
};

} // namespace blitz
