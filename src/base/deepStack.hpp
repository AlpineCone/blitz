#pragma once

#include <blitz/base/functionRef.hpp>
#include <cstdint>

namespace blitz
{

// Recursion this deep fits on any stack. The smallest ones have a few hundred kilobytes.
inline constexpr std::uint32_t SafeNestingDepth = 32;

// Runs `work` on a stack that is large enough for thousands of nested calls, and waits for it.
// This starts a thread, so it is only for work that needs it.
void runOnDeepStack(FunctionRef<void()> work);

// Uses the current stack for work with few levels.
inline void runNested(std::uint32_t depth, FunctionRef<void()> work)
{
    depth <= SafeNestingDepth ? work() : runOnDeepStack(work);
}

} // namespace blitz
