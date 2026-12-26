#pragma once

#include <array>
#include <bit>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

namespace blitz
{

// A little-endian number at any address. Structures of these describe parts of files, so they
// can be read and written in place.
template <typename Number>
    requires(std::integral<Number> || std::is_enum_v<Number>)
class Little
{
public:
    Little() = default;

    // Converts on its own, because the structures should be used like ordinary ones.
    Little(Number value) { store(value); } // NOLINT(google-explicit-constructor)

    Little& operator=(Number value)
    {
        store(value);
        return *this;
    }

    operator Number() const // NOLINT(google-explicit-constructor)
    {
        return static_cast<Number>(fromLittle(std::bit_cast<Bits>(bytes)));
    }

private:
    template <typename T>
    struct Underlying
    {
        using Type = T;
    };

    template <typename T>
        requires std::is_enum_v<T>
    struct Underlying<T>
    {
        using Type = std::underlying_type_t<T>;
    };

    using Bits = std::make_unsigned_t<typename Underlying<Number>::Type>;

    static constexpr Bits fromLittle(Bits value)
    {
        return std::endian::native == std::endian::little ? value : std::byteswap(value);
    }

    void store(Number value)
    {
        bytes = std::bit_cast<std::array<std::uint8_t, sizeof(Bits)>>(
            fromLittle(static_cast<Bits>(value)));
    }

    std::array<std::uint8_t, sizeof(Bits)> bytes = {};
};

using Little16 = Little<std::uint16_t>;
using Little32 = Little<std::uint32_t>;
using Little64 = Little<std::uint64_t>;

} // namespace blitz
