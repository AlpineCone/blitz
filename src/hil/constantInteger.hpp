#pragma once

#include "blitz/hil/module.hpp"

#include <cstdint>
#include <optional>

namespace blitz::hil
{

// The width of an integer type.
[[nodiscard]] std::uint32_t integerBits(const Module& module, Type type);

// The value of an integer expression, if it only consists of literals and constants.
[[nodiscard]] std::optional<WideInt> constantInteger(const Module& module, const Body& owner,
                                                     Node node);

} // namespace blitz::hil
