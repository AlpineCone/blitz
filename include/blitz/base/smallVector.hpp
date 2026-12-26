#pragma once

#include "blitz/base/allocator.hpp"
#include "blitz/base/assert.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

namespace blitz
{

// A growable array that stores its first `inlineCapacity` items inside itself.
template <typename T, std::uint32_t inlineCapacity = 8>
class SmallVector
{
public:
    using value_type = T; // NOLINT(readability-identifier-naming): name required by the standard

    SmallVector() : SmallVector(systemAllocator()) {}

    explicit SmallVector(Allocator& memory) : allocator(&memory) {}

    SmallVector(std::initializer_list<T> values, Allocator& memory = systemAllocator())
        : allocator(&memory)
    {
        append(std::span<const T>(values.begin(), values.size()));
    }

    explicit SmallVector(std::span<const T> values, Allocator& memory = systemAllocator())
        : allocator(&memory)
    {
        append(values);
    }

    SmallVector(const SmallVector& other) : allocator(other.allocator)
    {
        append(std::span<const T>(other));
    }

    SmallVector(SmallVector&& other) noexcept : allocator(other.allocator) { takeFrom(other); }

    ~SmallVector() { destroyStorage(); }

    SmallVector& operator=(const SmallVector& other)
    {
        if (this != &other)
        {
            clear();
            append(std::span<const T>(other));
        }
        return *this;
    }

    SmallVector& operator=(SmallVector&& other) noexcept
    {
        if (this != &other)
        {
            destroyStorage();
            allocator = other.allocator;
            takeFrom(other);
        }
        return *this;
    }

    [[nodiscard]] std::size_t size() const { return count; }

    [[nodiscard]] std::size_t capacity() const { return reserved; }

    [[nodiscard]] bool empty() const { return count == 0; }

    [[nodiscard]] T* data() { return items; }

    [[nodiscard]] const T* data() const { return items; }

    [[nodiscard]] T* begin() { return items; }

    [[nodiscard]] T* end() { return items + count; }

    [[nodiscard]] const T* begin() const { return items; }

    [[nodiscard]] const T* end() const { return items + count; }

    [[nodiscard]] T& operator[](std::size_t index)
    {
        check(index < count, "vector index out of range");
        return items[index];
    }

    [[nodiscard]] const T& operator[](std::size_t index) const
    {
        check(index < count, "vector index out of range");
        return items[index];
    }

    [[nodiscard]] T& front() { return (*this)[0]; }

    [[nodiscard]] const T& front() const { return (*this)[0]; }

    [[nodiscard]] T& back() { return (*this)[std::size_t{count} - 1]; }

    [[nodiscard]] const T& back() const { return (*this)[std::size_t{count} - 1]; }

    void push(const T& value) { emplace(value); }

    void push(T&& value) { emplace(std::move(value)); }

    template <typename... Arguments>
    T& emplace(Arguments&&... arguments)
    {
        if (count == reserved) [[unlikely]]
        {
            // The arguments may refer to an item of this vector, so build the new item first.
            T value(std::forward<Arguments>(arguments)...);
            grow(std::size_t{count} + 1);
            return *std::construct_at(items + count++, std::move(value));
        }
        return *std::construct_at(items + count++, std::forward<Arguments>(arguments)...);
    }

    // The values must not belong to this vector.
    void append(std::span<const T> values)
    {
        reserve(count + values.size());
        std::uninitialized_copy(values.begin(), values.end(), items + count);
        count += static_cast<std::uint32_t>(values.size());
    }

    T pop()
    {
        check(count > 0, "pop from an empty vector");
        T value = std::move(items[count - 1]);
        std::destroy_at(items + --count);
        return value;
    }

    void reserve(std::size_t wanted)
    {
        if (wanted > reserved)
        {
            grow(wanted);
        }
    }

    void resize(std::size_t newSize)
    {
        if (newSize < count)
        {
            truncate(newSize);
        }
        else
        {
            reserve(newSize);
            std::uninitialized_value_construct_n(items + count, newSize - count);
            count = static_cast<std::uint32_t>(newSize);
        }
    }

    void truncate(std::size_t newSize)
    {
        check(newSize <= count, "truncate cannot grow a vector");
        std::destroy(items + newSize, items + count);
        count = static_cast<std::uint32_t>(newSize);
    }

    void clear() { truncate(0); }

    friend bool operator==(const SmallVector& left, const SmallVector& right)
    {
        return std::ranges::equal(left, right);
    }

private:
    [[nodiscard]] T* inlineItems() { return reinterpret_cast<T*>(inlineStorage); }

    [[nodiscard]] bool isInline() const
    {
        return static_cast<const void*>(items) == static_cast<const void*>(inlineStorage);
    }

    void grow(std::size_t wanted)
    {
        constexpr std::size_t most = std::min<std::size_t>(
            std::numeric_limits<std::uint32_t>::max(),
            static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(T));
        if (wanted > most) [[unlikely]]
        {
            fatalError("vector is too large");
        }
        const std::size_t newCapacity =
            std::min(most, std::max({wanted, std::size_t{reserved} * 2, std::size_t{4}}));
        T* moved = static_cast<T*>(allocator->allocate(newCapacity * sizeof(T), alignof(T)));
        std::uninitialized_move(items, items + count, moved);
        const std::uint32_t oldCount = count;
        destroyStorage();
        items = moved;
        count = oldCount;
        reserved = static_cast<std::uint32_t>(newCapacity);
    }

    // Destroys the items and frees the heap block. The members keep their old values.
    void destroyStorage()
    {
        std::destroy(items, items + count);
        if (!isInline())
        {
            allocator->deallocate(items, std::size_t{reserved} * sizeof(T), alignof(T));
        }
    }

    void takeFrom(SmallVector& other)
    {
        if (other.isInline())
        {
            items = inlineItems();
            reserved = inlineCapacity;
            count = other.count;
            std::uninitialized_move(other.begin(), other.end(), items);
            other.clear();
        }
        else
        {
            items = std::exchange(other.items, other.inlineItems());
            count = std::exchange(other.count, 0);
            reserved = std::exchange(other.reserved, inlineCapacity);
        }
    }

    T* items = inlineItems();
    std::uint32_t count = 0;
    std::uint32_t reserved = inlineCapacity;
    Allocator* allocator;
    alignas(T) std::byte inlineStorage[std::max<std::size_t>(1, inlineCapacity * sizeof(T))];
};

} // namespace blitz
