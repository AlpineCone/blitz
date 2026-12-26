#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/hash.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/base/words.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace blitz
{

// The widest integer type that Blitz supports.
inline constexpr std::uint32_t MaxIntBits = 65535;

enum class Signedness : std::uint8_t
{
    Unsigned,
    Signed
};

// An integer with a fixed width from 1 to MaxIntBits. Like LIL integers it has no sign of its
// own: each operation that depends on the sign says how to read the bits. Arithmetic wraps.
class WideInt
{
public:
    using Word = words::Word;

    // A single zero bit.
    WideInt() : WideInt(1, 0) {}

    // Keeps the lowest `width` bits of the value.
    WideInt(std::uint32_t width, std::uint64_t value);
    WideInt(std::uint32_t width, std::span<const Word> value);

    // Repeats the sign bit of the value up to `width`.
    static WideInt fromSigned(std::uint32_t width, std::int64_t value);

    static WideInt zero(std::uint32_t width) { return {width, 0}; }

    static WideInt one(std::uint32_t width) { return {width, 1}; }

    static WideInt allOnes(std::uint32_t width) { return fromSigned(width, -1); }

    static WideInt smallest(std::uint32_t width, Signedness signedness);
    static WideInt largest(std::uint32_t width, Signedness signedness);

    // Reads digits in base 2, 8, 10 or 16. Underscores may separate digits. A leading minus sign
    // is accepted for signed values. Fails if the number does not fit.
    static Result<WideInt> parse(std::string_view text, std::uint32_t width, Signedness signedness,
                                 unsigned base = 10);
    [[nodiscard]] std::string toString(Signedness signedness, unsigned base = 10) const;

    [[nodiscard]] std::uint32_t width() const { return bitCount; }

    [[nodiscard]] std::span<const Word> asWords() const { return storage; }

    [[nodiscard]] bool bit(std::uint32_t index) const { return words::testBit(storage, index); }

    [[nodiscard]] bool signBit() const { return bit(bitCount - 1); }

    [[nodiscard]] bool isZero() const { return words::isZero(storage); }

    [[nodiscard]] bool isOne() const { return activeBits() == 1; }

    [[nodiscard]] bool isAllOnes() const { return countOnes() == bitCount; }

    [[nodiscard]] bool isPowerOfTwo() const { return countOnes() == 1; }

    [[nodiscard]] bool isNegative() const { return signBit(); }

    // The value if it fits in 64 bits.
    [[nodiscard]] std::optional<std::uint64_t> toUnsigned() const;
    [[nodiscard]] std::optional<std::int64_t> toSigned() const;

    // The number of bits the value needs when read as unsigned, or as signed with a sign bit.
    [[nodiscard]] std::uint32_t activeBits() const
    {
        return static_cast<std::uint32_t>(words::bitLength(storage));
    }

    [[nodiscard]] std::uint32_t signedBits() const;

    [[nodiscard]] std::uint32_t countOnes() const;

    [[nodiscard]] std::uint32_t countLeadingZeros() const { return bitCount - activeBits(); }

    [[nodiscard]] std::uint32_t countTrailingZeros() const; // The width for zero.

    [[nodiscard]] WideInt truncate(std::uint32_t newWidth) const;
    [[nodiscard]] WideInt extend(std::uint32_t newWidth, Signedness signedness) const;
    // Truncates or extends as needed.
    [[nodiscard]] WideInt resize(std::uint32_t newWidth, Signedness signedness) const;

    WideInt& operator+=(const WideInt& right);
    WideInt& operator-=(const WideInt& right);

    WideInt& operator*=(const WideInt& right) { return *this = *this * right; }

    WideInt& operator&=(const WideInt& right);
    WideInt& operator|=(const WideInt& right);
    WideInt& operator^=(const WideInt& right);

    friend WideInt operator+(WideInt left, const WideInt& right) { return left += right; }

    friend WideInt operator-(WideInt left, const WideInt& right) { return left -= right; }

    friend WideInt operator*(const WideInt& left, const WideInt& right);

    friend WideInt operator&(WideInt left, const WideInt& right) { return left &= right; }

    friend WideInt operator|(WideInt left, const WideInt& right) { return left |= right; }

    friend WideInt operator^(WideInt left, const WideInt& right) { return left ^= right; }

    WideInt operator~() const;

    WideInt operator-() const { return zero(bitCount) - *this; }

    // The divisor must not be zero. Signed division rounds toward zero, and the remainder has the
    // sign of the dividend. Dividing the smallest signed value by -1 wraps.
    struct Division;
    [[nodiscard]] Division divide(const WideInt& divisor, Signedness signedness) const;

    // Amounts of at least the width shift every bit out.
    [[nodiscard]] WideInt shiftLeft(std::uint32_t amount) const;
    [[nodiscard]] WideInt shiftRight(std::uint32_t amount, Signedness signedness) const;
    // The amount is taken modulo the width.
    [[nodiscard]] WideInt rotateLeft(std::uint32_t amount) const;
    [[nodiscard]] WideInt rotateRight(std::uint32_t amount) const;
    [[nodiscard]] WideInt reverseBits() const;
    [[nodiscard]] WideInt reverseBytes() const; // The width must be a multiple of 8.

    [[nodiscard]] WideInt absolute() const { return isNegative() ? -*this : *this; }

    // The wrapped result and whether it differs from the exact one.
    struct Overflowing;
    [[nodiscard]] Overflowing addOverflowing(const WideInt& right, Signedness signedness) const;
    [[nodiscard]] Overflowing subtractOverflowing(const WideInt& right,
                                                  Signedness signedness) const;
    [[nodiscard]] Overflowing multiplyOverflowing(const WideInt& right,
                                                  Signedness signedness) const;

    // The nearest representable value to the exact result.
    [[nodiscard]] WideInt addSaturating(const WideInt& right, Signedness signedness) const;
    [[nodiscard]] WideInt subtractSaturating(const WideInt& right, Signedness signedness) const;
    [[nodiscard]] WideInt multiplySaturating(const WideInt& right, Signedness signedness) const;

    // The upper half of the double-width product.
    [[nodiscard]] WideInt multiplyHigh(const WideInt& right, Signedness signedness) const;

    [[nodiscard]] std::strong_ordering compare(const WideInt& right, Signedness signedness) const;

    // Equal when both the width and the bits are equal.
    friend bool operator==(const WideInt& left, const WideInt& right)
    {
        return left.bitCount == right.bitCount && left.storage == right.storage;
    }

    friend std::uint64_t hashValue(const WideInt& value)
    {
        return combineHash(value.bitCount, hashRange(value.asWords()));
    }

private:
    void clearUnusedBits();

    std::uint32_t bitCount;
    SmallVector<Word, 2> storage; // Bits above the width are always zero.
};

struct WideInt::Division
{
    WideInt quotient;
    WideInt remainder;
};

struct WideInt::Overflowing
{
    WideInt value;
    bool overflowed;
};

} // namespace blitz
