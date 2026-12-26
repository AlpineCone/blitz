#pragma once

#include "blitz/base/assert.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/object/object.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace blitz::codegen
{

// The machine code of a function while it is being written, with the references to symbols in
// it. An encoder writes straight into the free space.
class CodeBuffer
{
public:
    // Returns room for `count` bytes at the end. `finish` tells how much of it was used.
    std::uint8_t* start(std::size_t count)
    {
        if (storage.size() - used < count) [[unlikely]]
        {
            storage.resize(std::max(storage.size() * 2, used + count + 1024));
        }
        return storage.data() + used;
    }

    void finish(const std::uint8_t* end)
    {
        used = static_cast<std::size_t>(end - storage.data());
        check(used <= storage.size(), "wrote past the end of the code buffer");
    }

    [[nodiscard]] std::size_t size() const { return used; }

    [[nodiscard]] std::span<const std::uint8_t> bytes() const { return {storage.data(), used}; }

    [[nodiscard]] std::uint32_t read32(std::size_t offset) const
    {
        std::uint32_t value = 0;
        for (unsigned index = 4; index-- > 0;)
        {
            value = value << 8 | storage[offset + index];
        }
        return value;
    }

    void write32(std::size_t offset, std::uint32_t value)
    {
        for (unsigned index = 0; index < 4; ++index)
        {
            storage[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void write8(std::size_t offset, std::uint8_t value) { storage[offset] = value; }

    void addRelocation(const object::Relocation& relocation) { ownRelocations.push(relocation); }

    [[nodiscard]] std::span<const object::Relocation> relocations() const { return ownRelocations; }

    void clear()
    {
        used = 0;
        ownRelocations.clear();
    }

private:
    SmallVector<std::uint8_t, 0> storage; // The part after `used` is free space.
    std::size_t used = 0;
    SmallVector<object::Relocation, 16> ownRelocations;
};

} // namespace blitz::codegen
