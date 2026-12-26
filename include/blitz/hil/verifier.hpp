#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/hil/module.hpp"

namespace blitz::hil
{

// Checks what depends on the order in which code runs: that variables have a value before they
// are used, that functions return, and that jumps have somewhere to go. The types were checked
// when the nodes were made. Only valid modules can be lowered.
bool verify(const Module& module, Diagnostics& diagnostics);

} // namespace blitz::hil
