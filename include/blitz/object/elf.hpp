#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/object/object.hpp"

#include <cstdint>
#include <vector>

namespace blitz::object
{

// Writes an object file that any linker for ELF systems can read.
[[nodiscard]] Result<std::vector<std::uint8_t>> writeElf(const Object& object);

} // namespace blitz::object
