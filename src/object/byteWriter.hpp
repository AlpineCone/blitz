#pragma once

#include "blitz/target/dataLayout.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace blitz::object
{

// Builds a file in memory. Numbers are little-endian.
class ByteWriter
{
public:
    template <std::unsigned_integral Number>
    void write(Number value)
    {
        for (std::size_t index = 0; index < sizeof(Number); ++index)
        {
            bytes.push_back(static_cast<std::uint8_t>(std::uint64_t{value} >> (8 * index)));
        }
    }

    void write(std::span<const std::uint8_t> data)
    {
        bytes.insert(bytes.end(), data.begin(), data.end());
    }

    // Writes a structure that has the layout of the file.
    template <typename Entry>
        requires(std::is_trivially_copyable_v<Entry> && alignof(Entry) == 1 &&
                 std::is_class_v<Entry>)
    void writeEntry(const Entry& entry)
    {
        const auto data = std::bit_cast<std::array<std::uint8_t, sizeof(Entry)>>(entry);
        write(std::span<const std::uint8_t>(data));
    }

    void writeZeros(std::uint64_t count) { bytes.resize(bytes.size() + count); }

    void align(std::uint64_t alignment) { bytes.resize(alignTo(bytes.size(), alignment)); }

    [[nodiscard]] std::uint64_t size() const { return bytes.size(); }

    std::vector<std::uint8_t> bytes;
};

// A table of names that end with a zero byte, starting with the empty one.
class NameTable
{
public:
    std::uint32_t add(std::string_view name)
    {
        if (name.empty())
        {
            return 0;
        }
        const auto offset = static_cast<std::uint32_t>(bytes.size());
        bytes.insert(bytes.end(), name.begin(), name.end());
        bytes.push_back(0);
        return offset;
    }

    std::vector<std::uint8_t> bytes = {0};
};

} // namespace blitz::object
