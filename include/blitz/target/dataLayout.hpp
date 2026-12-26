#pragma once

#include "blitz/base/floatValue.hpp"
#include "blitz/target/target.hpp"

#include <cstdint>

namespace blitz
{

// How much memory a value takes, in bytes. The size is a multiple of the alignment.
struct MemoryLayout
{
    std::uint64_t size;
    std::uint64_t alignment;

    friend bool operator==(const MemoryLayout&, const MemoryLayout&) = default;
};

// Rounds up to a multiple of a power of two.
constexpr std::uint64_t alignTo(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

// How a target stores simple values, following the rules of its C compiler.
class DataLayout
{
public:
    explicit DataLayout(const Target& target);

    [[nodiscard]] std::uint32_t pointerBits() const { return pointerWidth; }

    [[nodiscard]] MemoryLayout pointer() const { return {pointerWidth / 8, pointerWidth / 8}; }

    // Widths up to 64 take the next power of two of bytes. Wider ones take whole words, except
    // that 128-bit integers match C's __int128.
    [[nodiscard]] MemoryLayout integer(std::uint32_t width) const;
    [[nodiscard]] MemoryLayout floatingPoint(FloatKind kind) const;
    // A vector whose elements take `bits` bits in total.
    [[nodiscard]] MemoryLayout vector(std::uint64_t bits) const;

    // The alignment of the stack pointer at every call.
    [[nodiscard]] std::uint32_t stackAlignment() const { return 16; }

    // The largest object that pointer arithmetic can cross.
    [[nodiscard]] std::uint64_t largestObjectSize() const
    {
        return (std::uint64_t{1} << (pointerWidth - 1)) - 1;
    }

    // The type of C's `long double`.
    [[nodiscard]] FloatKind longDouble() const { return longDoubleKind; }

private:
    std::uint32_t pointerWidth;
    std::uint32_t wideIntAlignment; // For integers wider than 64 bits, except 128.
    std::uint32_t largestVectorAlignment;
    FloatKind longDoubleKind;
};

} // namespace blitz
