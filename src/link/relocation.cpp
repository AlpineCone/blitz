#include "link/relocation.hpp"

#include <utility>

namespace blitz::link
{
namespace
{

using object::RelocationKind;

[[nodiscard]] std::uint64_t valueOf(const object::Relocation& relocation,
                                    const RelocationAddresses& addresses)
{
    const std::uint64_t target = addresses.symbol + static_cast<std::uint64_t>(relocation.addend);
    switch (relocation.kind)
    {
    case RelocationKind::Absolute64:
        return target;
    case RelocationKind::Relative32:
    case RelocationKind::X86Call32:
    case RelocationKind::X86TableLoad32:
        return target - addresses.place;
    case RelocationKind::X86ThreadOffset32:
        return target - addresses.threadPointer;
    }
    std::unreachable();
}

} // namespace

bool isInReach(const object::Relocation& relocation, const RelocationAddresses& addresses)
{
    const auto value = static_cast<std::int64_t>(valueOf(relocation, addresses));
    return relocation.kind == RelocationKind::Absolute64 ||
           value == static_cast<std::int32_t>(value);
}

void relocate(std::span<std::uint8_t> section, const object::Relocation& relocation,
              const RelocationAddresses& addresses)
{
    const std::uint64_t value = valueOf(relocation, addresses);
    const std::size_t size = relocation.kind == RelocationKind::Absolute64 ? 8 : 4;
    for (std::size_t index = 0; index < size; ++index)
    {
        section[relocation.offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
    }
    if (relocation.kind == RelocationKind::X86TableLoad32)
    {
        // The address is known, so `mov` turns into `lea`.
        section[relocation.offset - 2] = 0x8d;
    }
}

} // namespace blitz::link
