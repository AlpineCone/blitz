#pragma once

#include "blitz/hil/node.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>

// The words and signs that the parser and the printer share.
namespace blitz::hil
{

// In the order of BinaryOperator and Comparison.
inline constexpr std::string_view OperatorSigns[] = {"+", "-", "*", "/",  "%",
                                                     "&", "|", "^", "<<", ">>"};
inline constexpr std::string_view ComparisonSigns[] = {"==", "!=", "<", "<=", ">", ">="};

// In the order of RuleKind.
inline constexpr std::string_view RuleNames[] = {"@checked", "@saturating", "@overflowing",
                                                 "@nowrap", "@unchecked"};

template <typename Kind>
[[nodiscard]] constexpr std::optional<Kind> findSign(std::span<const std::string_view> signs,
                                                     std::string_view sign)
{
    const auto found = std::ranges::find(signs, sign);
    return found != signs.end() ? std::optional(static_cast<Kind>(found - signs.begin()))
                                : std::nullopt;
}

template <typename Kind>
[[nodiscard]] constexpr std::string_view signOf(std::span<const std::string_view> signs, Kind kind)
{
    return signs[static_cast<std::size_t>(kind)];
}

struct NamedConversion
{
    std::string_view name;
    Conversion conversion;
};

// Those that are written as `@name(type, value)`.
inline constexpr NamedConversion NamedConversions[] = {
    {"@truncate", Conversion::Truncate},
    {"@bitCast", Conversion::Bitcast},
    {"@pointerCast", Conversion::Pointer},
    {"@fromAddress", Conversion::FromAddress},
};

// How strongly operators hold their operands.
namespace strength
{
inline constexpr int Choice = 0;
inline constexpr int Or = 1;
inline constexpr int And = 2;
inline constexpr int Compare = 3;
inline constexpr int Cast = 10;
inline constexpr int Unary = 11;
inline constexpr int Postfix = 12;

[[nodiscard]] constexpr int of(BinaryOperator operation)
{
    using enum BinaryOperator;
    switch (operation)
    {
    case Or:
        return 4;
    case Xor:
        return 5;
    case And:
        return 6;
    case ShiftLeft:
    case ShiftRight:
        return 7;
    case Add:
    case Subtract:
        return 8;
    default:
        return 9;
    }
}
} // namespace strength

} // namespace blitz::hil
