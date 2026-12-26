#include "blitz/base/floatValue.hpp"

#include "base/floatParts.hpp"

#include <algorithm>
#include <bit>
#include <utility>

namespace blitz
{
namespace
{

using detail::FloatClass;
using detail::FloatParts;
using detail::Significand;
using words::Word;
using words::WordBits;

constexpr std::array<FloatFormat, 6> Formats = {{
    {"bf16", 16, 8, 8, false},
    {"f16", 16, 5, 11, false},
    {"f32", 32, 8, 24, false},
    {"f64", 64, 11, 53, false},
    {"f80", 80, 15, 64, true},
    {"f128", 128, 15, 113, false},
}};

// The stored bits below the exponent.
unsigned fractionBits(const FloatFormat& format)
{
    return format.explicitLeadingBit ? format.precision : format.precision - 1U;
}

unsigned exponentMask(const FloatFormat& format)
{
    return (1U << format.exponentBits) - 1;
}

unsigned exponentField(const FloatValue& value)
{
    const FloatFormat& format = value.format();
    const WideInt field = value.toBits().shiftRight(fractionBits(format), Signedness::Unsigned);
    return static_cast<unsigned>(field.asWords()[0]) & exponentMask(format);
}

FloatValue assemble(FloatKind kind, bool negative, unsigned exponent, const WideInt& fraction)
{
    const FloatFormat& format = floatFormat(kind);
    WideInt bits = fraction.resize(format.bits, Signedness::Unsigned);
    const unsigned upper = exponent | (negative ? 1U << format.exponentBits : 0U);
    bits |= WideInt(format.bits, upper).shiftLeft(fractionBits(format));
    return FloatValue::fromBits(kind, bits);
}

WideInt fractionFrom(const FloatFormat& format, const Significand& significand)
{
    return {fractionBits(format), significand};
}

bool isUnsupportedEncoding(const FloatValue& value)
{
    // The x87 format can encode numbers whose leading bit contradicts the exponent.
    return value.format().explicitLeadingBit && exponentField(value) != 0 &&
           !value.toBits().bit(value.format().precision - 1U);
}

// Shifts right, rounds the last remaining bit, and returns whether anything was lost.
bool shiftRightRounded(Significand& significand, std::size_t amount, bool sticky, bool negative,
                       RoundingMode rounding)
{
    const bool half = amount != 0 && words::testBit(significand, amount - 1);
    const bool below = sticky || (amount != 0 && words::anyBitBelow(significand, amount - 1));
    words::shiftRight(significand, amount);

    bool roundUp = false;
    switch (rounding)
    {
    case RoundingMode::NearestEven:
        roundUp = half && (below || (significand[0] & 1) != 0);
        break;
    case RoundingMode::NearestAway:
        roundUp = half;
        break;
    case RoundingMode::TowardZero:
        break;
    case RoundingMode::Down:
        roundUp = negative && (half || below);
        break;
    case RoundingMode::Up:
        roundUp = !negative && (half || below);
        break;
    }
    if (roundUp)
    {
        words::add(significand, {}, true);
    }
    return half || below;
}

// Shifts right and folds the lost bits into the lowest bit.
void shiftRightSticky(std::span<Word> value, std::size_t amount)
{
    const bool lost = words::anyBitBelow(value, amount);
    words::shiftRight(value, amount);
    value[0] |= Word{lost};
}

FloatResult invalidResult(FloatKind kind)
{
    return {FloatValue::quietNan(kind), {.invalid = true}};
}

FloatValue quieted(const FloatValue& nan)
{
    if (isUnsupportedEncoding(nan))
    {
        return FloatValue::quietNan(nan.kind());
    }
    const FloatFormat& format = nan.format();
    return FloatValue::fromBits(
        nan.kind(), nan.toBits() | WideInt::one(format.bits).shiftLeft(format.precision - 2U));
}

// The result of an operation when at least one operand is NaN.
FloatResult propagateNan(std::initializer_list<const FloatValue*> operands)
{
    FloatFlags flags;
    const FloatValue* first = nullptr;
    for (const FloatValue* operand : operands)
    {
        if (operand->isNan())
        {
            first = first == nullptr ? operand : first;
            flags.invalid |= operand->isSignalingNan();
        }
    }
    return {quieted(*first), flags};
}

FloatResult roundOrZero(FloatKind kind, const FloatParts& parts, RoundingMode rounding)
{
    if (parts.kind == FloatClass::Zero)
    {
        return {FloatValue::zero(kind, parts.negative)};
    }
    return detail::roundToFormat(kind, parts, rounding);
}

FloatResult addParts(FloatKind kind, FloatParts left, FloatParts right, RoundingMode rounding)
{
    if (left.kind == FloatClass::Infinity || right.kind == FloatClass::Infinity)
    {
        if (left.kind == right.kind && left.negative != right.negative)
        {
            return invalidResult(kind);
        }
        const bool negative = left.kind == FloatClass::Infinity ? left.negative : right.negative;
        return {FloatValue::infinity(kind, negative)};
    }
    if (left.kind == FloatClass::Zero && right.kind == FloatClass::Zero)
    {
        const bool negative =
            left.negative == right.negative ? left.negative : rounding == RoundingMode::Down;
        return {FloatValue::zero(kind, negative)};
    }
    if (left.kind == FloatClass::Zero)
    {
        return detail::roundToFormat(kind, right, rounding);
    }
    if (right.kind == FloatClass::Zero)
    {
        return detail::roundToFormat(kind, left, rounding);
    }

    // Align both numbers to one exponent. Beyond this distance the smaller number only matters
    // for rounding, so its lost bits can be folded together.
    constexpr int farApart = 260;
    if (left.exponent < right.exponent)
    {
        std::swap(left, right);
    }
    const int distance = left.exponent - right.exponent;
    const int shift = std::min(distance, farApart);
    words::shiftLeft(left.significand, static_cast<std::size_t>(shift));
    shiftRightSticky(right.significand, static_cast<std::size_t>(distance - shift));

    FloatParts sum{.kind = FloatClass::Finite,
                   .negative = left.negative,
                   .exponent = left.exponent - shift,
                   .significand = left.significand};
    if (left.negative == right.negative)
    {
        words::add(sum.significand, right.significand);
    }
    else if (words::compare(left.significand, right.significand) >= 0)
    {
        words::subtract(sum.significand, right.significand);
    }
    else
    {
        sum.negative = right.negative;
        sum.significand = right.significand;
        words::subtract(sum.significand, left.significand);
    }
    if (words::isZero(sum.significand))
    {
        return {FloatValue::zero(kind, rounding == RoundingMode::Down)};
    }
    return detail::roundToFormat(kind, sum, rounding);
}

// Neither operand may be NaN. Multiplying zero by infinity gives a NaN class.
FloatParts multiplyParts(const FloatParts& left, const FloatParts& right)
{
    FloatParts product{.negative = left.negative != right.negative,
                       .exponent = left.exponent + right.exponent};
    if (left.kind == FloatClass::Infinity || right.kind == FloatClass::Infinity)
    {
        const bool hasZero = left.kind == FloatClass::Zero || right.kind == FloatClass::Zero;
        product.kind = hasZero ? FloatClass::Nan : FloatClass::Infinity;
    }
    else if (left.kind == FloatClass::Finite && right.kind == FloatClass::Finite)
    {
        product.kind = FloatClass::Finite;
        words::multiply(product.significand, left.significand, right.significand);
    }
    return product;
}

} // namespace

namespace detail
{

FloatParts unpack(const FloatValue& value)
{
    const FloatFormat& format = value.format();
    const unsigned exponent = exponentField(value);
    const WideInt fraction = value.toBits().truncate(fractionBits(format));

    FloatParts parts{.negative = value.isNegative()};
    std::ranges::copy(fraction.asWords(), parts.significand.begin());
    const unsigned leadingBit = format.precision - 1U;

    if (exponent == exponentMask(format))
    {
        const WideInt payload = fraction.truncate(std::min(fraction.width(), leadingBit));
        const bool isInfinity = payload.isZero() && !isUnsupportedEncoding(value);
        parts.kind = isInfinity ? FloatClass::Infinity : FloatClass::Nan;
        return parts;
    }
    if (isUnsupportedEncoding(value))
    {
        parts.kind = FloatClass::Nan;
        return parts;
    }
    if (exponent != 0 && !format.explicitLeadingBit)
    {
        parts.significand[leadingBit / WordBits] |= Word{1} << (leadingBit % WordBits);
    }
    parts.kind = words::isZero(parts.significand) ? FloatClass::Zero : FloatClass::Finite;
    const int unbiased = exponent == 0 ? format.smallestExponent()
                                       : static_cast<int>(exponent) - format.largestExponent();
    parts.exponent = unbiased - static_cast<int>(leadingBit);
    return parts;
}

FloatResult roundToFormat(FloatKind kind, const FloatParts& parts, RoundingMode rounding,
                          bool sticky)
{
    const FloatFormat& format = floatFormat(kind);
    const int leadingBit = format.precision - 1;
    Significand significand = parts.significand;

    // Pick the exponent of the last bit that the format can keep.
    const int topExponent = parts.exponent + static_cast<int>(words::bitLength(significand)) - 1;
    int exponent = std::max(topExponent, format.smallestExponent()) - leadingBit;
    FloatFlags flags;
    if (exponent > parts.exponent)
    {
        flags.inexact =
            shiftRightRounded(significand, static_cast<std::size_t>(exponent - parts.exponent),
                              sticky, parts.negative, rounding);
    }
    else
    {
        check(!sticky, "not enough bits to round correctly");
        words::shiftLeft(significand, static_cast<std::size_t>(parts.exponent - exponent));
    }
    flags.underflow = flags.inexact && topExponent < format.smallestExponent();
    if (words::testBit(significand, format.precision))
    {
        words::shiftRight(significand, 1);
        ++exponent;
    }

    const bool isNormal = words::testBit(significand, static_cast<std::size_t>(leadingBit));
    if (isNormal && exponent + leadingBit > format.largestExponent())
    {
        flags.overflow = true;
        flags.inexact = true;
        const bool awayFromZero =
            rounding == RoundingMode::NearestEven || rounding == RoundingMode::NearestAway ||
            rounding == (parts.negative ? RoundingMode::Down : RoundingMode::Up);
        return {awayFromZero ? FloatValue::infinity(kind, parts.negative)
                             : FloatValue::largest(kind, parts.negative),
                flags};
    }
    const int field = isNormal ? exponent + leadingBit + format.largestExponent() : 0;
    return {assemble(kind, parts.negative, static_cast<unsigned>(field),
                     fractionFrom(format, significand)),
            flags};
}

FloatParts partsFromWords(bool negative, std::span<const Word> value, int exponent)
{
    FloatParts parts{.kind = FloatClass::Finite, .negative = negative, .exponent = exponent};
    constexpr std::size_t kept = 256;
    const std::size_t length = words::bitLength(value);
    if (length == 0)
    {
        parts.kind = FloatClass::Zero;
        return parts;
    }
    if (length <= kept)
    {
        std::ranges::copy(value.first((length + WordBits - 1) / WordBits),
                          parts.significand.begin());
        return parts;
    }
    SmallVector<Word, 16> shifted(value);
    shiftRightSticky(shifted, length - kept);
    std::copy_n(shifted.begin(), kept / WordBits, parts.significand.begin());
    parts.exponent += static_cast<int>(length - kept);
    return parts;
}

} // namespace detail

const FloatFormat& floatFormat(FloatKind kind)
{
    return Formats[static_cast<std::size_t>(kind)];
}

FloatValue FloatValue::zero(FloatKind kind, bool negative)
{
    return FloatValue(kind).withSign(negative);
}

FloatValue FloatValue::infinity(FloatKind kind, bool negative)
{
    const FloatFormat& format = floatFormat(kind);
    WideInt fraction = WideInt::zero(fractionBits(format));
    if (format.explicitLeadingBit)
    {
        fraction = WideInt::smallest(fraction.width(), Signedness::Signed);
    }
    return assemble(kind, negative, exponentMask(format), fraction);
}

FloatValue FloatValue::quietNan(FloatKind kind)
{
    return quieted(infinity(kind));
}

FloatValue FloatValue::largest(FloatKind kind, bool negative)
{
    const FloatFormat& format = floatFormat(kind);
    return assemble(kind, negative, exponentMask(format) - 1,
                    WideInt::allOnes(fractionBits(format)));
}

FloatValue FloatValue::smallestNormal(FloatKind kind)
{
    const FloatFormat& format = floatFormat(kind);
    WideInt fraction = WideInt::zero(fractionBits(format));
    if (format.explicitLeadingBit)
    {
        fraction = WideInt::smallest(fraction.width(), Signedness::Signed);
    }
    return assemble(kind, false, 1, fraction);
}

FloatValue FloatValue::smallestSubnormal(FloatKind kind)
{
    return fromBits(kind, WideInt::one(floatFormat(kind).bits));
}

FloatValue FloatValue::fromBits(FloatKind kind, const WideInt& bits)
{
    check(bits.width() == floatFormat(kind).bits, "wrong number of bits for this float type");
    FloatValue value(kind);
    std::ranges::copy(bits.asWords(), value.bits.begin());
    return value;
}

FloatValue FloatValue::fromHost(float value)
{
    return fromBits(FloatKind::F32, WideInt(32, std::bit_cast<std::uint32_t>(value)));
}

FloatValue FloatValue::fromHost(double value)
{
    return fromBits(FloatKind::F64, WideInt(64, std::bit_cast<std::uint64_t>(value)));
}

double FloatValue::toHostDouble() const
{
    const FloatResult converted = convert(FloatKind::F64);
    check(!converted.flags.inexact, "the value does not fit in an f64");
    return std::bit_cast<double>(converted.value.bits[0]);
}

FloatResult FloatValue::fromInt(FloatKind kind, const WideInt& value, Signedness signedness,
                                RoundingMode rounding)
{
    const bool negative = signedness == Signedness::Signed && value.isNegative();
    const WideInt magnitude = negative ? -value : value;
    return roundOrZero(kind, detail::partsFromWords(negative, magnitude.asWords(), 0), rounding);
}

bool FloatValue::isNegative() const
{
    return words::testBit(bits, format().bits - 1U);
}

bool FloatValue::isNan() const
{
    return detail::unpack(*this).kind == FloatClass::Nan;
}

bool FloatValue::isSignalingNan() const
{
    return isNan() &&
           (isUnsupportedEncoding(*this) || !words::testBit(bits, format().precision - 2U));
}

bool FloatValue::isInfinity() const
{
    return detail::unpack(*this).kind == FloatClass::Infinity;
}

bool FloatValue::isZero() const
{
    return detail::unpack(*this).kind == FloatClass::Zero;
}

bool FloatValue::isSubnormal() const
{
    const FloatParts parts = detail::unpack(*this);
    return parts.kind == FloatClass::Finite &&
           words::bitLength(parts.significand) < format().precision;
}

FloatValue FloatValue::withSign(bool negative) const
{
    FloatValue result = *this;
    const unsigned sign = format().bits - 1U;
    Word& word = result.bits[sign / WordBits];
    const Word mask = Word{1} << (sign % WordBits);
    word = negative ? word | mask : word & ~mask;
    return result;
}

FloatResult FloatValue::add(const FloatValue& right, RoundingMode rounding) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return propagateNan({this, &right});
    }
    return addParts(type, detail::unpack(*this), detail::unpack(right), rounding);
}

FloatResult FloatValue::subtract(const FloatValue& right, RoundingMode rounding) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return propagateNan({this, &right});
    }
    return add(right.negated(), rounding);
}

FloatResult FloatValue::multiply(const FloatValue& right, RoundingMode rounding) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return propagateNan({this, &right});
    }
    const FloatParts product = multiplyParts(detail::unpack(*this), detail::unpack(right));
    if (product.kind == FloatClass::Nan)
    {
        return invalidResult(type);
    }
    if (product.kind == FloatClass::Infinity)
    {
        return {infinity(type, product.negative)};
    }
    return roundOrZero(type, product, rounding);
}

FloatResult FloatValue::multiplyAdd(const FloatValue& factor, const FloatValue& addend,
                                    RoundingMode rounding) const
{
    check(type == factor.type && type == addend.type, "float types differ");
    if (isNan() || factor.isNan() || addend.isNan())
    {
        return propagateNan({this, &factor, &addend});
    }
    const FloatParts product = multiplyParts(detail::unpack(*this), detail::unpack(factor));
    if (product.kind == FloatClass::Nan)
    {
        return invalidResult(type);
    }
    return addParts(type, product, detail::unpack(addend), rounding);
}

FloatResult FloatValue::divide(const FloatValue& right, RoundingMode rounding) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return propagateNan({this, &right});
    }
    const FloatParts dividend = detail::unpack(*this);
    const FloatParts divisor = detail::unpack(right);
    const bool negative = dividend.negative != divisor.negative;
    if (dividend.kind == divisor.kind && dividend.kind != FloatClass::Finite)
    {
        return invalidResult(type);
    }
    if (dividend.kind == FloatClass::Infinity || divisor.kind == FloatClass::Zero)
    {
        return {infinity(type, negative), {.divideByZero = dividend.kind != FloatClass::Infinity}};
    }
    if (dividend.kind == FloatClass::Zero || divisor.kind == FloatClass::Infinity)
    {
        return {zero(type, negative)};
    }

    // Widen the dividend so that the quotient has more bits than any format keeps.
    constexpr int extraBits = 240;
    Significand numerator = dividend.significand;
    words::shiftLeft(numerator, extraBits);
    FloatParts quotient{.kind = FloatClass::Finite,
                        .negative = negative,
                        .exponent = dividend.exponent - divisor.exponent - extraBits};
    Significand rest;
    words::divide(quotient.significand, rest, numerator, divisor.significand);
    return detail::roundToFormat(type, quotient, rounding, !words::isZero(rest));
}

FloatResult FloatValue::remainder(const FloatValue& right) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return propagateNan({this, &right});
    }
    const FloatParts dividend = detail::unpack(*this);
    FloatParts divisor = detail::unpack(right);
    if (dividend.kind == FloatClass::Infinity || divisor.kind == FloatClass::Zero)
    {
        return invalidResult(type);
    }
    if (dividend.kind == FloatClass::Zero || divisor.kind == FloatClass::Infinity)
    {
        return {*this};
    }

    FloatParts result = dividend;
    Significand quotient;
    if (dividend.exponent < divisor.exponent)
    {
        const int distance = divisor.exponent - dividend.exponent;
        if (distance > format().precision)
        {
            return {*this}; // The divisor is larger than the dividend.
        }
        words::shiftLeft(divisor.significand, static_cast<std::size_t>(distance));
        words::divide(quotient, result.significand, dividend.significand, divisor.significand);
    }
    else
    {
        // Bring down a few hundred zero bits at a time, as in long division.
        words::divide(quotient, result.significand, dividend.significand, divisor.significand);
        for (int left = dividend.exponent - divisor.exponent; left > 0;)
        {
            const int step = std::min(left, 256);
            Significand shifted = result.significand;
            words::shiftLeft(shifted, static_cast<std::size_t>(step));
            words::divide(quotient, result.significand, shifted, divisor.significand);
            left -= step;
        }
        result.exponent = divisor.exponent;
    }
    if (words::isZero(result.significand))
    {
        return {zero(type, dividend.negative)};
    }
    return detail::roundToFormat(type, result, RoundingMode::NearestEven);
}

FloatResult FloatValue::squareRoot(RoundingMode rounding) const
{
    if (isNan())
    {
        return propagateNan({this});
    }
    const FloatParts parts = detail::unpack(*this);
    if (parts.kind == FloatClass::Zero)
    {
        return {*this};
    }
    if (parts.negative)
    {
        return invalidResult(type);
    }
    if (parts.kind == FloatClass::Infinity)
    {
        return {*this};
    }

    // Widen the significand, keeping the exponent even, then take the integer square root one
    // bit at a time.
    const int extraBits = parts.exponent % 2 == 0 ? 240 : 241;
    Significand rest = parts.significand;
    words::shiftLeft(rest, static_cast<std::size_t>(extraBits));
    Significand root = {};
    for (std::size_t bit = (words::bitLength(rest) - 1) / 2 + 1; bit-- > 0;)
    {
        // Try to set the bit: (root + 2^bit)^2 = root^2 + (2 * root + 2^bit) * 2^bit.
        Significand step = root;
        words::shiftLeft(step, 1);
        step[bit / WordBits] |= Word{1} << (bit % WordBits);
        words::shiftLeft(step, bit);
        if (words::compare(rest, step) >= 0)
        {
            words::subtract(rest, step);
            root[bit / WordBits] |= Word{1} << (bit % WordBits);
        }
    }
    const FloatParts result{.kind = FloatClass::Finite,
                            .exponent = (parts.exponent - extraBits) / 2,
                            .significand = root};
    return detail::roundToFormat(type, result, rounding, !words::isZero(rest));
}

FloatResult FloatValue::roundToIntegral(RoundingMode rounding) const
{
    if (isNan())
    {
        return propagateNan({this});
    }
    FloatParts parts = detail::unpack(*this);
    if (parts.kind != FloatClass::Finite || parts.exponent >= 0)
    {
        return {*this};
    }
    const bool inexact =
        shiftRightRounded(parts.significand, static_cast<std::size_t>(-parts.exponent), false,
                          parts.negative, rounding);
    parts.exponent = 0;
    if (words::isZero(parts.significand))
    {
        return {zero(type, parts.negative), {.inexact = inexact}};
    }
    FloatResult result = detail::roundToFormat(type, parts, rounding);
    result.flags.inexact = inexact;
    return result;
}

FloatResult FloatValue::convert(FloatKind target, RoundingMode rounding) const
{
    if (target == type && !isNan())
    {
        return {*this};
    }
    const FloatParts parts = detail::unpack(*this);
    switch (parts.kind)
    {
    case FloatClass::Zero:
    case FloatClass::Finite:
        return roundOrZero(target, parts, rounding);
    case FloatClass::Infinity:
        return {infinity(target, parts.negative)};
    case FloatClass::Nan:
        break;
    }
    // Keep the sign and the upper bits of the payload.
    const auto [nan, flags] = propagateNan({this});
    const std::uint32_t oldBits = format().precision - 1U;
    const std::uint32_t newBits = floatFormat(target).precision - 1U;
    WideInt payload = nan.toBits().truncate(oldBits);
    payload = newBits < oldBits
                  ? payload.shiftRight(oldBits - newBits, Signedness::Unsigned).truncate(newBits)
                  : payload.extend(newBits, Signedness::Unsigned).shiftLeft(newBits - oldBits);
    const std::uint32_t targetBits = floatFormat(target).bits;
    const FloatValue base = infinity(target, nan.isNegative());
    return {fromBits(target, base.toBits() | payload.extend(targetBits, Signedness::Unsigned)),
            flags};
}

FloatToIntResult FloatValue::toInt(std::uint32_t width, Signedness signedness,
                                   RoundingMode rounding) const
{
    FloatParts parts = detail::unpack(*this);
    if (parts.kind == FloatClass::Nan)
    {
        return {WideInt::zero(width), {.invalid = true}};
    }
    if (parts.kind == FloatClass::Zero)
    {
        return {WideInt::zero(width)};
    }
    const auto outOfRange = [&]
    {
        return FloatToIntResult{parts.negative ? WideInt::smallest(width, signedness)
                                               : WideInt::largest(width, signedness),
                                {.invalid = true}};
    };
    if (parts.kind == FloatClass::Infinity)
    {
        return outOfRange();
    }

    bool inexact = false;
    if (parts.exponent < 0)
    {
        inexact = shiftRightRounded(parts.significand, static_cast<std::size_t>(-parts.exponent),
                                    false, parts.negative, rounding);
        parts.exponent = 0;
    }
    const std::size_t length =
        words::bitLength(parts.significand) + static_cast<std::size_t>(parts.exponent);
    if (length > width)
    {
        return outOfRange();
    }
    const WideInt magnitude =
        WideInt(width, parts.significand).shiftLeft(static_cast<std::uint32_t>(parts.exponent));
    if (signedness == Signedness::Unsigned)
    {
        if (parts.negative && !magnitude.isZero())
        {
            return outOfRange();
        }
    }
    else if (magnitude.signBit() &&
             !(parts.negative && magnitude == WideInt::smallest(width, signedness)))
    {
        return outOfRange();
    }
    return {parts.negative ? -magnitude : magnitude, {.inexact = inexact}};
}

FloatResult FloatValue::selectOrdered(const FloatValue& right, bool wantSmaller,
                                      bool numberWins) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        FloatResult result = propagateNan({this, &right});
        if (numberWins && !(isNan() && right.isNan()))
        {
            result.value = isNan() ? right : *this;
        }
        return result;
    }
    const std::partial_ordering order = compare(right);
    const bool isSmaller = order == 0 ? isNegative() : order < 0;
    return {isSmaller == wantSmaller ? *this : right};
}

FloatResult FloatValue::minimum(const FloatValue& right) const
{
    return selectOrdered(right, true, false);
}

FloatResult FloatValue::maximum(const FloatValue& right) const
{
    return selectOrdered(right, false, false);
}

FloatResult FloatValue::minimumNumber(const FloatValue& right) const
{
    return selectOrdered(right, true, true);
}

FloatResult FloatValue::maximumNumber(const FloatValue& right) const
{
    return selectOrdered(right, false, true);
}

std::partial_ordering FloatValue::compare(const FloatValue& right) const
{
    check(type == right.type, "float types differ");
    if (isNan() || right.isNan())
    {
        return std::partial_ordering::unordered;
    }
    const bool leftZero = isZero();
    const bool rightZero = right.isZero();
    if (leftZero && rightZero)
    {
        return std::partial_ordering::equivalent;
    }
    if (leftZero)
    {
        return right.isNegative() ? std::partial_ordering::greater : std::partial_ordering::less;
    }
    if (rightZero || isNegative() != right.isNegative())
    {
        return isNegative() ? std::partial_ordering::less : std::partial_ordering::greater;
    }
    // With equal signs, the bits of finite numbers and infinities sort by magnitude.
    const std::strong_ordering magnitude = words::compare(absolute().bits, right.absolute().bits);
    return isNegative() ? 0 <=> magnitude : magnitude;
}

} // namespace blitz
