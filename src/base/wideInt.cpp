#include "blitz/base/wideInt.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <functional>
#include <utility>

namespace blitz
{
namespace
{

using words::Word;
using words::WordBits;

std::size_t wordsFor(std::uint32_t width)
{
    return (std::size_t{width} + WordBits - 1) / WordBits;
}

// The value of a digit in any base up to 16, or 16 if the character is not a digit.
unsigned digitValue(char character)
{
    if (character >= '0' && character <= '9')
    {
        return static_cast<unsigned>(character - '0');
    }
    if (character >= 'a' && character <= 'f')
    {
        return static_cast<unsigned>(character - 'a') + 10;
    }
    if (character >= 'A' && character <= 'F')
    {
        return static_cast<unsigned>(character - 'A') + 10;
    }
    return 16;
}

} // namespace

WideInt::WideInt(std::uint32_t width, std::uint64_t value)
    : WideInt(width, std::span<const Word>(&value, 1))
{}

WideInt::WideInt(std::uint32_t width, std::span<const Word> value) : bitCount(width)
{
    check(width >= 1 && width <= MaxIntBits, "integer width out of range");
    storage.append(value.first(std::min(value.size(), wordsFor(width))));
    storage.resize(wordsFor(width));
    clearUnusedBits();
}

WideInt WideInt::fromSigned(std::uint32_t width, std::int64_t value)
{
    WideInt result(width, static_cast<std::uint64_t>(value));
    if (value < 0)
    {
        std::ranges::fill(std::span(result.storage).subspan(1), ~Word{0});
        result.clearUnusedBits();
    }
    return result;
}

WideInt WideInt::smallest(std::uint32_t width, Signedness signedness)
{
    return signedness == Signedness::Unsigned ? zero(width) : one(width).shiftLeft(width - 1);
}

WideInt WideInt::largest(std::uint32_t width, Signedness signedness)
{
    return ~smallest(width, signedness);
}

Result<WideInt> WideInt::parse(std::string_view text, std::uint32_t width, Signedness signedness,
                               unsigned base)
{
    check(base == 2 || base == 8 || base == 10 || base == 16, "unsupported number base");
    std::string_view digits = text;
    const bool negative = digits.starts_with('-');
    if (negative)
    {
        if (signedness == Signedness::Unsigned)
        {
            return failure(std::format("'{}' is negative, but the type is unsigned", text));
        }
        digits.remove_prefix(1);
    }
    if (digits.empty() || digits.front() == '_' || digits.back() == '_')
    {
        return failure(std::format("'{}' is not a number", text));
    }

    const auto tooLarge = [&]
    {
        return failure(std::format("{} does not fit in {} {} bits", text, width,
                                   signedness == Signedness::Signed ? "signed" : "unsigned"));
    };
    WideInt result = zero(width);
    bool overflowed = false;
    for (const char character : digits)
    {
        if (character == '_')
        {
            continue;
        }
        const unsigned digit = digitValue(character);
        if (digit >= base)
        {
            return failure(std::format("'{}' is not a base {} number", text, base));
        }
        overflowed |= words::multiplyAdd(result.storage, base, digit) != 0;
        const std::size_t before = words::bitLength(result.storage);
        overflowed |= before > width;
        result.clearUnusedBits();
    }
    if (overflowed)
    {
        return tooLarge();
    }
    if (signedness == Signedness::Signed)
    {
        const bool isSmallest = result == smallest(width, Signedness::Signed);
        if (result.signBit() && !(negative && isSmallest))
        {
            return tooLarge();
        }
    }
    return negative ? -result : result;
}

std::string WideInt::toString(Signedness signedness, unsigned base) const
{
    check(base >= 2 && base <= 16, "unsupported number base");
    if (isZero())
    {
        return "0";
    }
    const bool negative = signedness == Signedness::Signed && isNegative();
    WideInt rest = negative ? -*this : *this;

    // Take out as many digits per long division as fit in one word.
    Word chunkValue = base;
    unsigned chunkDigits = 1;
    while (chunkValue <= ~Word{0} / base)
    {
        chunkValue *= base;
        ++chunkDigits;
    }
    std::string text;
    while (!rest.isZero())
    {
        Word chunk = words::divideSmall(rest.storage, chunkValue);
        for (unsigned index = 0; index < chunkDigits; ++index)
        {
            text += "0123456789abcdef"[chunk % base];
            chunk /= base;
        }
    }
    text.erase(text.find_last_not_of('0') + 1);
    if (negative)
    {
        text += '-';
    }
    std::ranges::reverse(text);
    return text;
}

std::optional<std::uint64_t> WideInt::toUnsigned() const
{
    if (activeBits() > WordBits)
    {
        return std::nullopt;
    }
    return storage[0];
}

std::optional<std::int64_t> WideInt::toSigned() const
{
    if (signedBits() > WordBits)
    {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(resize(WordBits, Signedness::Signed).storage[0]);
}

std::uint32_t WideInt::signedBits() const
{
    return (isNegative() ? (~*this).activeBits() : activeBits()) + 1;
}

std::uint32_t WideInt::countOnes() const
{
    int count = 0;
    for (const Word word : storage)
    {
        count += std::popcount(word);
    }
    return static_cast<std::uint32_t>(count);
}

std::uint32_t WideInt::countTrailingZeros() const
{
    for (std::size_t index = 0; index < storage.size(); ++index)
    {
        if (storage[index] != 0)
        {
            return static_cast<std::uint32_t>(
                index * WordBits + static_cast<std::size_t>(std::countr_zero(storage[index])));
        }
    }
    return bitCount;
}

WideInt WideInt::truncate(std::uint32_t newWidth) const
{
    check(newWidth <= bitCount, "truncation cannot widen an integer");
    return {newWidth, storage};
}

WideInt WideInt::extend(std::uint32_t newWidth, Signedness signedness) const
{
    check(newWidth >= bitCount, "extension cannot narrow an integer");
    WideInt result(newWidth, storage);
    if (signedness == Signedness::Signed && isNegative())
    {
        const std::size_t top = storage.size() - 1;
        const std::uint32_t used = bitCount % WordBits;
        if (used != 0)
        {
            result.storage[top] |= ~Word{0} << used;
        }
        std::ranges::fill(std::span(result.storage).subspan(top + 1), ~Word{0});
        result.clearUnusedBits();
    }
    return result;
}

WideInt WideInt::resize(std::uint32_t newWidth, Signedness signedness) const
{
    return newWidth < bitCount ? truncate(newWidth) : extend(newWidth, signedness);
}

WideInt& WideInt::operator+=(const WideInt& right)
{
    check(bitCount == right.bitCount, "integer widths differ");
    words::add(storage, right.storage);
    clearUnusedBits();
    return *this;
}

WideInt& WideInt::operator-=(const WideInt& right)
{
    check(bitCount == right.bitCount, "integer widths differ");
    words::subtract(storage, right.storage);
    clearUnusedBits();
    return *this;
}

WideInt operator*(const WideInt& left, const WideInt& right)
{
    check(left.bitCount == right.bitCount, "integer widths differ");
    WideInt result = WideInt::zero(left.bitCount);
    words::multiply(result.storage, left.storage, right.storage);
    result.clearUnusedBits();
    return result;
}

WideInt& WideInt::operator&=(const WideInt& right)
{
    check(bitCount == right.bitCount, "integer widths differ");
    std::ranges::transform(storage, right.storage, storage.begin(), std::bit_and{});
    return *this;
}

WideInt& WideInt::operator|=(const WideInt& right)
{
    check(bitCount == right.bitCount, "integer widths differ");
    std::ranges::transform(storage, right.storage, storage.begin(), std::bit_or{});
    return *this;
}

WideInt& WideInt::operator^=(const WideInt& right)
{
    check(bitCount == right.bitCount, "integer widths differ");
    std::ranges::transform(storage, right.storage, storage.begin(), std::bit_xor{});
    return *this;
}

WideInt WideInt::operator~() const
{
    WideInt result = *this;
    for (Word& word : result.storage)
    {
        word = ~word;
    }
    result.clearUnusedBits();
    return result;
}

WideInt::Division WideInt::divide(const WideInt& divisor, Signedness signedness) const
{
    check(bitCount == divisor.bitCount, "integer widths differ");
    check(!divisor.isZero(), "division by zero");
    if (signedness == Signedness::Signed && (isNegative() || divisor.isNegative()))
    {
        Division result = absolute().divide(divisor.absolute(), Signedness::Unsigned);
        if (isNegative() != divisor.isNegative())
        {
            result.quotient = -result.quotient;
        }
        if (isNegative())
        {
            result.remainder = -result.remainder;
        }
        return result;
    }
    Division result{zero(bitCount), zero(bitCount)};
    words::divide(result.quotient.storage, result.remainder.storage, storage, divisor.storage);
    return result;
}

WideInt WideInt::shiftLeft(std::uint32_t amount) const
{
    WideInt result = *this;
    words::shiftLeft(result.storage, amount);
    result.clearUnusedBits();
    return result;
}

WideInt WideInt::shiftRight(std::uint32_t amount, Signedness signedness) const
{
    if (signedness == Signedness::Signed && isNegative())
    {
        return ~(~*this).shiftRight(amount, Signedness::Unsigned);
    }
    WideInt result = *this;
    words::shiftRight(result.storage, amount);
    return result;
}

WideInt WideInt::rotateLeft(std::uint32_t amount) const
{
    amount %= bitCount;
    return shiftLeft(amount) | shiftRight(bitCount - amount, Signedness::Unsigned);
}

WideInt WideInt::rotateRight(std::uint32_t amount) const
{
    return rotateLeft(bitCount - amount % bitCount);
}

WideInt WideInt::reverseBits() const
{
    WideInt result = zero(bitCount);
    for (std::uint32_t index = 0; index < bitCount; ++index)
    {
        if (bit(index))
        {
            const std::uint32_t mirrored = bitCount - 1 - index;
            result.storage[mirrored / WordBits] |= Word{1} << (mirrored % WordBits);
        }
    }
    return result;
}

WideInt WideInt::reverseBytes() const
{
    check(bitCount % 8 == 0, "byte reversal needs a whole number of bytes");
    WideInt result = *this;
    std::ranges::reverse(result.storage);
    for (Word& word : result.storage)
    {
        word = std::byteswap(word);
    }
    // A partly used top word leaves its unused bytes at the bottom.
    words::shiftRight(result.storage, storage.size() * WordBits - bitCount);
    return result;
}

WideInt::Overflowing WideInt::addOverflowing(const WideInt& right, Signedness signedness) const
{
    WideInt sum = *this + right;
    const bool overflowed =
        signedness == Signedness::Unsigned
            ? sum.compare(right, Signedness::Unsigned) < 0
            : isNegative() == right.isNegative() && sum.isNegative() != isNegative();
    return {std::move(sum), overflowed};
}

WideInt::Overflowing WideInt::subtractOverflowing(const WideInt& right, Signedness signedness) const
{
    WideInt difference = *this - right;
    const bool overflowed =
        signedness == Signedness::Unsigned
            ? compare(right, Signedness::Unsigned) < 0
            : isNegative() != right.isNegative() && difference.isNegative() != isNegative();
    return {std::move(difference), overflowed};
}

WideInt::Overflowing WideInt::multiplyOverflowing(const WideInt& right, Signedness signedness) const
{
    check(bitCount == right.bitCount, "integer widths differ");
    if (signedness == Signedness::Signed)
    {
        // Multiply the magnitudes. The product may reach one more on the negative side.
        const bool negative = isNegative() != right.isNegative();
        auto [magnitude, overflowed] =
            absolute().multiplyOverflowing(right.absolute(), Signedness::Unsigned);
        const bool fits = !magnitude.signBit() ||
                          (negative && magnitude == smallest(bitCount, Signedness::Signed));
        return {negative ? -magnitude : std::move(magnitude), overflowed || !fits};
    }
    SmallVector<Word, 4> product;
    product.resize(storage.size() * 2);
    words::multiply(product, storage, right.storage);
    return {WideInt(bitCount, product), words::bitLength(product) > bitCount};
}

WideInt WideInt::addSaturating(const WideInt& right, Signedness signedness) const
{
    auto [sum, overflowed] = addOverflowing(right, signedness);
    if (!overflowed)
    {
        return sum;
    }
    const bool towardSmallest = signedness == Signedness::Signed && isNegative();
    return towardSmallest ? smallest(bitCount, signedness) : largest(bitCount, signedness);
}

WideInt WideInt::subtractSaturating(const WideInt& right, Signedness signedness) const
{
    auto [difference, overflowed] = subtractOverflowing(right, signedness);
    if (!overflowed)
    {
        return difference;
    }
    const bool towardLargest = signedness == Signedness::Signed && !isNegative();
    return towardLargest ? largest(bitCount, signedness) : smallest(bitCount, signedness);
}

WideInt WideInt::multiplySaturating(const WideInt& right, Signedness signedness) const
{
    auto [product, overflowed] = multiplyOverflowing(right, signedness);
    if (!overflowed)
    {
        return product;
    }
    const bool towardSmallest =
        signedness == Signedness::Signed && isNegative() != right.isNegative();
    return towardSmallest ? smallest(bitCount, signedness) : largest(bitCount, signedness);
}

WideInt WideInt::multiplyHigh(const WideInt& right, Signedness signedness) const
{
    check(bitCount == right.bitCount, "integer widths differ");
    SmallVector<Word, 4> product;
    product.resize(storage.size() * 2);
    words::multiply(product, storage, right.storage);
    words::shiftRight(product, bitCount);
    WideInt high(bitCount, product);
    if (signedness == Signedness::Signed)
    {
        // Reading a negative factor as unsigned adds 2^width times the other factor.
        if (isNegative())
        {
            high -= right;
        }
        if (right.isNegative())
        {
            high -= *this;
        }
    }
    return high;
}

std::strong_ordering WideInt::compare(const WideInt& right, Signedness signedness) const
{
    check(bitCount == right.bitCount, "integer widths differ");
    if (signedness == Signedness::Signed && isNegative() != right.isNegative())
    {
        return isNegative() ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return words::compare(storage, right.storage);
}

void WideInt::clearUnusedBits()
{
    const std::uint32_t used = bitCount % WordBits;
    if (used != 0)
    {
        storage.back() &= ~Word{0} >> (WordBits - used);
    }
}

} // namespace blitz
