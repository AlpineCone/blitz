// Conversion between floating-point numbers and text.

#include "base/floatParts.hpp"
#include "blitz/base/floatValue.hpp"
#include "blitz/base/naturalNumber.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>

namespace blitz
{
namespace
{

using detail::FloatClass;
using detail::FloatParts;
using words::Word;

// No number halfway between two f128 values has more significant digits than this, so any
// further digits only matter by being zero or not.
constexpr std::size_t MaxDecimalDigits = 12000;
// Beyond this power of ten, in either direction, every format overflows or rounds to nothing.
constexpr std::int64_t FarDecimalExponent = 5100;
constexpr std::int64_t FarBinaryExponent = 1'000'000;

char lowerCase(char character)
{
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

bool equalsIgnoringCase(std::string_view text, std::string_view lower)
{
    return std::ranges::equal(text, lower, {}, lowerCase);
}

std::optional<unsigned> hexDigit(char character)
{
    const char lower = lowerCase(character);
    if (lower >= '0' && lower <= '9')
    {
        return static_cast<unsigned>(lower - '0');
    }
    if (lower >= 'a' && lower <= 'f')
    {
        return static_cast<unsigned>(lower - 'a') + 10;
    }
    return std::nullopt;
}

// The parts of a number as written: digits, how many follow the point, and the exponent.
struct WrittenNumber
{
    std::string digits;
    std::int64_t fractionDigits = 0;
    std::int64_t exponent = 0;
};

std::optional<std::int64_t> readExponent(std::string_view text)
{
    const bool negative = text.starts_with('-');
    if (negative || text.starts_with('+'))
    {
        text.remove_prefix(1);
    }
    if (text.empty())
    {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (const char character : text)
    {
        if (character < '0' || character > '9')
        {
            return std::nullopt;
        }
        // Digits can shift the point by at most the length of the text, so clamp far above that.
        value = std::min<std::int64_t>(value * 10 + (character - '0'), std::int64_t{1} << 40);
    }
    return negative ? -value : value;
}

std::optional<WrittenNumber> readNumber(std::string_view text, unsigned base, char exponentMark)
{
    WrittenNumber number;
    bool seenPoint = false;
    bool seenDigit = false;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const char character = text[index];
        if (character == '.' && !seenPoint)
        {
            seenPoint = true;
        }
        else if (lowerCase(character) == exponentMark)
        {
            const auto exponent = readExponent(text.substr(index + 1));
            if (!exponent)
            {
                return std::nullopt;
            }
            number.exponent = *exponent;
            break;
        }
        else if (const auto digit = hexDigit(character); digit && *digit < base)
        {
            seenDigit = true;
            if (!number.digits.empty() || *digit != 0)
            {
                number.digits += character;
            }
            number.fractionDigits += seenPoint ? 1 : 0;
        }
        else
        {
            return std::nullopt;
        }
    }
    return seenDigit ? std::optional(std::move(number)) : std::nullopt;
}

int clampExponent(std::int64_t exponent)
{
    return static_cast<int>(std::clamp(exponent, -FarBinaryExponent, FarBinaryExponent));
}

FloatResult roundHexadecimal(const WrittenNumber& number, bool negative, FloatKind kind,
                             RoundingMode rounding)
{
    NaturalNumber value;
    std::size_t used = 0;
    bool lostDigits = false;
    for (const char character : number.digits)
    {
        if (used < MaxDecimalDigits)
        {
            value.multiplyAdd(16, hexDigit(character).value_or(0));
            ++used;
        }
        else
        {
            lostDigits |= character != '0';
        }
    }
    const auto dropped = static_cast<std::int64_t>(number.digits.size() - used);
    if (lostDigits)
    {
        value.shiftLeft(1);
        value += NaturalNumber(1);
    }
    const std::int64_t exponent =
        number.exponent + 4 * (dropped - number.fractionDigits) - (lostDigits ? 1 : 0);
    return detail::roundToFormat(
        kind, detail::partsFromWords(negative, value.asWords(), clampExponent(exponent)), rounding);
}

FloatResult roundDecimal(const WrittenNumber& number, bool negative, FloatKind kind,
                         RoundingMode rounding)
{
    std::int64_t exponent = number.exponent - number.fractionDigits;
    const auto digitCount = static_cast<std::int64_t>(number.digits.size());
    const std::int64_t magnitude = exponent + digitCount;
    if (magnitude > FarDecimalExponent || magnitude < -FarDecimalExponent)
    {
        const int farAway = clampExponent(magnitude > 0 ? FarBinaryExponent : -FarBinaryExponent);
        return detail::roundToFormat(kind, detail::partsFromWords(negative, {{Word{1}}}, farAway),
                                     rounding);
    }

    // Collect the digits in chunks that fit in one word.
    std::string_view digits = number.digits;
    bool lostDigits = false;
    if (digits.size() > MaxDecimalDigits)
    {
        lostDigits = digits.find_first_not_of('0', MaxDecimalDigits) != std::string_view::npos;
        exponent += static_cast<std::int64_t>(digits.size() - MaxDecimalDigits);
        digits = digits.substr(0, MaxDecimalDigits);
    }
    NaturalNumber numerator;
    for (std::size_t start = 0; start < digits.size(); start += 19)
    {
        Word chunk = 0;
        Word scale = 1;
        for (const char character : digits.substr(start, 19))
        {
            chunk = chunk * 10 + static_cast<Word>(character - '0');
            scale *= 10;
        }
        numerator.multiplyAdd(scale, chunk);
    }
    if (lostDigits)
    {
        numerator.multiplyAdd(10, 1);
        --exponent;
    }

    if (exponent >= 0)
    {
        numerator = numerator * NaturalNumber::powerOfTen(static_cast<std::size_t>(exponent));
        return detail::roundToFormat(kind, detail::partsFromWords(negative, numerator.asWords(), 0),
                                     rounding);
    }
    // Scale the numerator so that the quotient has more bits than any format keeps.
    const NaturalNumber denominator =
        NaturalNumber::powerOfTen(static_cast<std::size_t>(-exponent));
    constexpr std::size_t quotientBits = 130;
    const std::size_t wanted = denominator.bitLength() + quotientBits;
    const std::size_t shift = wanted - std::min(wanted, numerator.bitLength());
    numerator.shiftLeft(shift);
    const NaturalNumber quotient = numerator.divide(denominator);
    return detail::roundToFormat(
        kind, detail::partsFromWords(negative, quotient.asWords(), -static_cast<int>(shift)),
        rounding, !numerator.isZero());
}

struct ShortestDigits
{
    std::string digits;
    int pointPosition; // The value is 0.digits * 10^pointPosition.
};

// Steele and White's algorithm in the form given by Burger and Dybvig, "Printing Floating-Point
// Numbers Quickly and Accurately". It produces digits until they identify the number uniquely.
ShortestDigits shortestDigits(const FloatValue& value)
{
    const FloatFormat& format = value.format();
    const FloatParts parts = detail::unpack(value);
    const NaturalNumber significand(parts.significand);
    const int smallestExponent = format.smallestExponent() - (format.precision - 1);
    // A reader that rounds to even accepts the exact midpoint when the significand is even.
    const bool acceptsMidpoint = (parts.significand[0] & 1) == 0;
    // Just above a power of two, the gap below is half the gap above.
    const bool unevenGaps = parts.exponent > smallestExponent &&
                            significand.bitLength() == format.precision &&
                            !words::anyBitBelow(parts.significand, format.precision - 1U);

    // The value is numerator / denominator, and the gaps are in units of the denominator.
    NaturalNumber numerator = significand;
    NaturalNumber denominator(1);
    NaturalNumber gapAbove(1);
    NaturalNumber gapBelow(1);
    if (parts.exponent >= 0)
    {
        const auto exponent = static_cast<std::size_t>(parts.exponent);
        numerator.shiftLeft(exponent);
        gapAbove.shiftLeft(exponent);
        gapBelow.shiftLeft(exponent);
    }
    else
    {
        denominator.shiftLeft(static_cast<std::size_t>(-parts.exponent));
    }
    // Scale by two so that half gaps are whole numbers, and once more for an uneven gap.
    const std::size_t scale = unevenGaps ? 2 : 1;
    numerator.shiftLeft(scale);
    denominator.shiftLeft(scale);
    gapAbove.shiftLeft(scale - 1);

    // Estimate the decimal exponent. The estimate is exact or one too small.
    const int topExponent = parts.exponent + static_cast<int>(significand.bitLength()) - 1;
    const auto scaled = static_cast<std::int64_t>(topExponent) * 30103;
    int point = static_cast<int>(scaled >= 0 ? scaled / 100000 : -((-scaled + 99999) / 100000));
    if (point >= 0)
    {
        denominator = denominator * NaturalNumber::powerOfTen(static_cast<std::size_t>(point));
    }
    else
    {
        const NaturalNumber power = NaturalNumber::powerOfTen(static_cast<std::size_t>(-point));
        numerator = numerator * power;
        gapAbove = gapAbove * power;
        gapBelow = gapBelow * power;
    }
    const auto reachesNext = [&](const NaturalNumber& rest)
    {
        NaturalNumber upper = rest;
        upper += gapAbove;
        return acceptsMidpoint ? upper >= denominator : upper > denominator;
    };
    while (reachesNext(numerator))
    {
        denominator.multiplyAdd(10, 0);
        ++point;
    }

    ShortestDigits result{.digits = {}, .pointPosition = point};
    for (;;)
    {
        numerator.multiplyAdd(10, 0);
        gapAbove.multiplyAdd(10, 0);
        gapBelow.multiplyAdd(10, 0);
        const NaturalNumber quotient = numerator.divide(denominator);
        auto digit = quotient.isZero() ? 0U : static_cast<unsigned>(quotient.asWords()[0]);
        const bool lowEnough = acceptsMidpoint ? numerator <= gapBelow : numerator < gapBelow;
        const bool highEnough = reachesNext(numerator);
        if (lowEnough || highEnough)
        {
            // When both neighbors identify the number, take the closer one, or the even digit.
            bool roundUp = highEnough;
            if (lowEnough && highEnough)
            {
                numerator.shiftLeft(1);
                const std::strong_ordering middle = numerator <=> denominator;
                roundUp = middle > 0 || (middle == 0 && digit % 2 != 0);
            }
            digit += roundUp ? 1U : 0U;
            result.digits += static_cast<char>('0' + digit);
            return result;
        }
        result.digits += static_cast<char>('0' + digit);
    }
}

} // namespace

Result<FloatResult> FloatValue::parse(std::string_view text, FloatKind kind, RoundingMode rounding)
{
    std::string_view number = text;
    const bool negative = number.starts_with('-');
    if (negative || number.starts_with('+'))
    {
        number.remove_prefix(1);
    }
    if (equalsIgnoringCase(number, "inf") || equalsIgnoringCase(number, "infinity"))
    {
        return FloatResult{infinity(kind, negative)};
    }
    if (equalsIgnoringCase(number, "nan"))
    {
        return FloatResult{quietNan(kind).withSign(negative)};
    }

    const bool hexadecimal = number.starts_with("0x") || number.starts_with("0X");
    const std::optional<WrittenNumber> written =
        hexadecimal ? readNumber(number.substr(2), 16, 'p') : readNumber(number, 10, 'e');
    if (!written)
    {
        return failure(std::format("'{}' is not a floating-point number", text));
    }
    if (written->digits.empty())
    {
        return FloatResult{zero(kind, negative)};
    }
    return hexadecimal ? roundHexadecimal(*written, negative, kind, rounding)
                       : roundDecimal(*written, negative, kind, rounding);
}

std::string FloatValue::toString() const
{
    const std::string sign = isNegative() ? "-" : "";
    if (isNan())
    {
        return sign + "nan";
    }
    if (isInfinity())
    {
        return sign + "inf";
    }
    if (isZero())
    {
        return sign + "0.0";
    }

    const auto [digits, point] = shortestDigits(*this);
    const int count = static_cast<int>(digits.size());
    if (point > 0 && point <= 16)
    {
        if (count <= point)
        {
            return sign + digits + std::string(static_cast<std::size_t>(point - count), '0') + ".0";
        }
        const auto split = static_cast<std::size_t>(point);
        return sign + digits.substr(0, split) + "." + digits.substr(split);
    }
    if (point <= 0 && point > -4)
    {
        return sign + "0." + std::string(static_cast<std::size_t>(-point), '0') + digits;
    }
    const std::string fraction = count > 1 ? "." + digits.substr(1) : "";
    return std::format("{}{}{}e{}", sign, digits[0], fraction, point - 1);
}

std::string FloatValue::toHexString() const
{
    if (!isFinite())
    {
        return toString();
    }
    const std::string sign = isNegative() ? "-" : "";
    if (isZero())
    {
        return sign + "0x0p0";
    }
    const FloatParts parts = detail::unpack(*this);
    const auto length = static_cast<std::uint32_t>(words::bitLength(parts.significand));
    // Line the bits after the leading one up with hexadecimal digits.
    const std::uint32_t fractionWidth = (length - 1 + 3) / 4 * 4;
    const WideInt aligned =
        WideInt(fractionWidth + 4, parts.significand).shiftLeft(fractionWidth - (length - 1));
    std::string digits = aligned.toString(Signedness::Unsigned, 16).substr(1);
    digits.erase(digits.find_last_not_of('0') + 1);
    const int exponent = parts.exponent + static_cast<int>(length) - 1;
    return std::format("{}0x1{}{}p{}", sign, digits.empty() ? "" : ".", digits, exponent);
}

} // namespace blitz
