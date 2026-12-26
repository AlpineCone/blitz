#pragma once

#include "blitz/base/assert.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace blitz
{

// A typed 32-bit index. IL objects refer to each other with handles instead of pointers,
// which halves their size and keeps them valid when tables grow or are saved to disk.
template <typename Tag>
class Handle
{
public:
    constexpr Handle() = default;

    constexpr explicit Handle(std::size_t index) : value(static_cast<std::uint32_t>(index))
    {
        check(index < invalidValue, "too many objects for a 32-bit handle");
    }

    [[nodiscard]] constexpr bool isValid() const { return value != invalidValue; }

    [[nodiscard]] constexpr std::uint32_t index() const
    {
        check(isValid(), "reading the index of an invalid handle");
        return value;
    }

    friend constexpr auto operator<=>(Handle, Handle) = default;

private:
    static constexpr std::uint32_t invalidValue = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t value = invalidValue;
};

} // namespace blitz
