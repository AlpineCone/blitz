#pragma once

#include "blitz/base/allocator.hpp"
#include "blitz/base/assert.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace blitz
{

// Hands out memory that is all released at once. Allocation is a pointer increment.
// Destructors do not run, so only trivially destructible objects can live here.
class Arena
{
public:
    explicit Arena(Allocator& memory = systemAllocator()) : source(&memory) {}

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    Arena(Arena&& other) noexcept;
    Arena& operator=(Arena&& other) noexcept;

    ~Arena() { release(); }

    [[nodiscard]] void* allocate(std::size_t size, std::size_t alignment)
    {
        check(std::has_single_bit(alignment), "alignment must be a power of two");
        const auto address = reinterpret_cast<std::uintptr_t>(cursor);
        const std::size_t padding = (0 - address) & (alignment - 1);
        const auto available = static_cast<std::size_t>(limit - cursor);
        if (padding <= available && size <= available - padding && cursor != nullptr) [[likely]]
        {
            std::byte* result = cursor + padding;
            cursor = result + size;
            return result;
        }
        return allocateSlow(size, alignment);
    }

    template <typename T, typename... Arguments>
    [[nodiscard]] T* create(Arguments&&... arguments)
    {
        static_assert(std::is_trivially_destructible_v<T>, "arena objects are never destroyed");
        return std::construct_at(static_cast<T*>(allocate(sizeof(T), alignof(T))),
                                 std::forward<Arguments>(arguments)...);
    }

    template <typename T>
    [[nodiscard]] std::span<T> createArray(std::size_t count)
    {
        static_assert(std::is_trivially_destructible_v<T>, "arena objects are never destroyed");
        if (count == 0)
        {
            return {};
        }
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) [[unlikely]]
        {
            fatalError("arena array is too large");
        }
        T* first = static_cast<T*>(allocate(count * sizeof(T), alignof(T)));
        std::uninitialized_value_construct_n(first, count);
        return {first, count};
    }

    template <typename T>
    [[nodiscard]] std::span<T> copyArray(std::span<const T> items)
    {
        std::span<T> copy = createArray<T>(items.size());
        std::ranges::copy(items, copy.begin());
        return copy;
    }

    [[nodiscard]] std::string_view copyString(std::string_view text);

    // Frees everything but keeps one block, so that a reused arena stops allocating.
    void reset();
    // Frees everything.
    void release();

    // Bytes obtained from the allocator, including space not handed out yet.
    [[nodiscard]] std::size_t reservedBytes() const { return reserved; }

private:
    struct Block
    {
        Block* previous;
        std::size_t size; // Includes this header.
    };

    static constexpr std::size_t firstBlockSize = 4096;
    static constexpr std::size_t largestBlockSize = std::size_t{1} << 20;

    void* allocateSlow(std::size_t size, std::size_t alignment);
    void useBlock(Block* block);

    Allocator* source;
    Block* newest = nullptr;
    std::byte* cursor = nullptr;
    std::byte* limit = nullptr;
    std::size_t reserved = 0;
    std::size_t nextBlockSize = firstBlockSize;
};

} // namespace blitz
