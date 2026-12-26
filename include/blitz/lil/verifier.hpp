#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/lil/module.hpp"

namespace blitz::lil
{

// Check every rule of docs/lil.md that does not depend on run-time values: types, dominance,
// blocks, calls, memory operations and symbols. Each problem becomes an error that names the
// function, the block and the instruction. Return whether there was none.
bool verify(const Module& module, Diagnostics& diagnostics);
// The function alone. Safe to call for different functions at the same time.
bool verify(const Function& function, Diagnostics& diagnostics);

} // namespace blitz::lil
