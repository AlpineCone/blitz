#pragma once

#include "blitz/base/handle.hpp"

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>

namespace blitz
{

// Hashes are the same on every host and in every run, so output never depends on them.

constexpr std::uint64_t mixHash(std::uint64_t value)
{
    value ^= value >> 32;
    value *= 0xe9846af9b1a615dULL;
    value ^= value >> 32;
    value *= 0xe9846af9b1a615dULL;
    value ^= value >> 28;
    return value;
}

constexpr std::uint64_t combineHash(std::uint64_t seed, std::uint64_t value)
{
    return mixHash(seed + 0x9e3779b97f4a7c15ULL + value);
}

constexpr std::uint64_t hashValue(std::string_view text)
{
    std::uint64_t hash = text.size();
    std::size_t position = 0;
    if !consteval
    {
        // The same as below, with whole words.
        for (; position + sizeof(std::uint64_t) <= text.size(); position += sizeof(std::uint64_t))
        {
            std::uint64_t word = 0;
            std::memcpy(&word, text.data() + position, sizeof(word));
            hash = combineHash(
                hash, std::endian::native == std::endian::little ? word : std::byteswap(word));
        }
    }
    while (position < text.size())
    {
        std::uint64_t word = 0;
        for (unsigned shift = 0; shift < 64 && position < text.size(); shift += 8)
        {
            word |= static_cast<std::uint64_t>(static_cast<unsigned char>(text[position++]))
                    << shift;
        }
        hash = combineHash(hash, word);
    }
    return hash;
}

template <typename T>
    requires(std::integral<T> || std::is_enum_v<T>)
constexpr std::uint64_t hashValue(T value)
{
    return mixHash(static_cast<std::uint64_t>(value));
}

template <typename Tag>
constexpr std::uint64_t hashValue(Handle<Tag> handle)
{
    return mixHash(handle.isValid() ? handle.index() : ~std::uint64_t{0});
}

template <typename T>
constexpr std::uint64_t hashRange(std::span<const T> values)
{
    std::uint64_t hash = values.size();
    for (const T& value : values)
    {
        hash = combineHash(hash, hashValue(value));
    }
    return hash;
}

} // namespace blitz
