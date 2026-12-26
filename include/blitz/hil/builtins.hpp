#pragma once

#include "blitz/hil/node.hpp"
#include "blitz/lil/operation.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace blitz::hil
{

struct BuiltinInfo
{
    std::string_view name; // Without the `@`.
    std::uint8_t operandCount = 0;
    std::uint8_t orderCount = 0; // Memory orders after the operands.
};

[[nodiscard]] const BuiltinInfo& builtinInfo(BuiltinKind kind);
[[nodiscard]] std::optional<BuiltinKind> builtinFromName(std::string_view name);

[[nodiscard]] std::string_view orderingName(lil::Ordering ordering);
[[nodiscard]] std::optional<lil::Ordering> orderingFromName(std::string_view name);

// The memory orders in the `number` of a Builtin node.
[[nodiscard]] constexpr lil::Ordering builtinOrder(const NodeData& data, unsigned position = 0)
{
    return static_cast<lil::Ordering>(data.number >> (8 * position) & 0xff);
}

} // namespace blitz::hil
