#include "blitz/target/dataLayout.hpp"

#include <algorithm>
#include <bit>

namespace blitz
{
namespace
{

FloatKind longDoubleOf(const Target& target)
{
    if (target.arch == Arch::X86_64)
    {
        switch (target.environment)
        {
        case Environment::Msvc:
            return FloatKind::F64;
        case Environment::Android:
            return FloatKind::F128;
        default:
            return FloatKind::F80;
        }
    }
    return target.isApple() || target.os == Os::Windows ? FloatKind::F64 : FloatKind::F128;
}

} // namespace

DataLayout::DataLayout(const Target& target)
    : pointerWidth(target.arch == Arch::Wasm32 ? 32 : 64),
      wideIntAlignment(target.arch == Arch::AArch64 ? 16 : 8),
      largestVectorAlignment(target.arch == Arch::X86_64 ? 64 : 16),
      longDoubleKind(longDoubleOf(target))
{}

MemoryLayout DataLayout::integer(std::uint32_t width) const
{
    if (width == 128)
    {
        return {16, 16};
    }
    if (width <= 64)
    {
        const std::uint64_t size = std::bit_ceil((std::uint64_t{width} + 7) / 8);
        return {size, size};
    }
    return {alignTo((std::uint64_t{width} + 7) / 8, wideIntAlignment), wideIntAlignment};
}

MemoryLayout DataLayout::floatingPoint(FloatKind kind) const
{
    // The 10 bytes of an f80 are padded to 16, as C does on 64-bit x86.
    const std::uint64_t size = std::bit_ceil(floatFormat(kind).bits / std::uint64_t{8});
    return {size, size};
}

MemoryLayout DataLayout::vector(std::uint64_t bits) const
{
    const std::uint64_t bytes = bits / 8 + (bits % 8 != 0 ? 1 : 0);
    const std::uint64_t alignment = bytes >= largestVectorAlignment
                                        ? largestVectorAlignment
                                        : std::bit_ceil(std::max<std::uint64_t>(bytes, 1));
    return {alignTo(bytes, alignment), alignment};
}

} // namespace blitz
