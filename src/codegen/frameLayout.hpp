#pragma once

#include "blitz/base/assert.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/target/dataLayout.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace blitz::codegen
{

// Hands out the stack memory of a function. Offsets count down from the frame pointer, which
// is aligned to 16 bytes. Freed memory is used again.
class FrameLayout
{
public:
    // `reserved` bytes right below the frame pointer stay untouched.
    void clear(std::uint64_t reserved)
    {
        used = reserved;
        for (auto& list : freeLists)
        {
            list.clear();
        }
    }

    // The alignment can be up to 16. The result is never zero.
    std::int32_t allocate(std::uint64_t size, std::uint64_t alignment)
    {
        const std::uint64_t rounded = roundedSize(size);
        if (rounded <= largestReused)
        {
            auto& list = freeLists[rounded / 8 - 1];
            if (!list.empty() && (alignment <= 8 || list.back() % 16 == 0))
            {
                return list.pop();
            }
        }
        used = alignTo(used + rounded, std::max<std::uint64_t>(alignment, 8));
        return isTooLarge() ? -8 : static_cast<std::int32_t>(-static_cast<std::int64_t>(used));
    }

    void release(std::int32_t offset, std::uint64_t size)
    {
        const std::uint64_t rounded = roundedSize(size);
        if (rounded <= largestReused)
        {
            freeLists[rounded / 8 - 1].push(offset);
        }
    }

    [[nodiscard]] std::uint64_t size() const { return used; }

    // Offsets no longer fit into an instruction. The function cannot be compiled.
    [[nodiscard]] bool isTooLarge() const
    {
        return used > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) / 2;
    }

private:
    static constexpr std::uint64_t largestReused = 64;

    static std::uint64_t roundedSize(std::uint64_t size)
    {
        return alignTo(std::max<std::uint64_t>(size, 1), 8);
    }

    std::uint64_t used = 0;
    SmallVector<std::int32_t, 8> freeLists[largestReused / 8];
};

} // namespace blitz::codegen
