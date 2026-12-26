#pragma once

#include <source_location>
#include <string_view>

namespace blitz
{

// True when the library was built to verify its own invariants.
inline constexpr bool ChecksEnabled = BLITZ_ENABLE_CHECKS != 0;

// Reports a bug in Blitz or in the calling program, then ends the process.
// Problems in the user's input are reported as diagnostics instead.
[[noreturn]] void fatalError(std::string_view message,
                             std::source_location where = std::source_location::current());

// Verifies an invariant. Costs nothing when checks are disabled.
constexpr void check([[maybe_unused]] bool condition, [[maybe_unused]] const char* message,
                     [[maybe_unused]] std::source_location where = std::source_location::current())
{
    if constexpr (ChecksEnabled)
    {
        if (!condition) [[unlikely]]
        {
            fatalError(message, where);
        }
    }
}

} // namespace blitz
