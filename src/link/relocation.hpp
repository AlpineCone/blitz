#pragma once

#include "blitz/object/object.hpp"

#include <cstdint>
#include <span>

namespace blitz::link
{

// The addresses that a relocation needs once everything has its place.
struct RelocationAddresses
{
    std::uint64_t symbol = 0;
    std::uint64_t place = 0;         // Of the bytes that change.
    std::uint64_t threadPointer = 0; // Where it would point for the initial thread data.
};

// Whether a 32-bit distance reaches the symbol. Addresses with 64 bits reach everything.
[[nodiscard]] bool isInReach(const object::Relocation& relocation,
                             const RelocationAddresses& addresses);

// Writes the reference into the bytes, which start at the place of the relocation. Loads from an
// address table become calculations of the address.
void relocate(std::span<std::uint8_t> section, const object::Relocation& relocation,
              const RelocationAddresses& addresses);

} // namespace blitz::link
