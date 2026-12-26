#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/module.hpp"

#include <memory>

namespace blitz::hil
{

// Translates a verified module to LIL. Computes the initial values of globals on the way, which
// may run code of the module. Returns null after reporting an error.
[[nodiscard]] std::unique_ptr<lil::Module> lower(const Module& module, Diagnostics& diagnostics);

} // namespace blitz::hil
