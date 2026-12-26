#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/module.hpp"

#include <cstdint>
#include <memory>

namespace blitz::hil
{

struct LowerOptions
{
    // How many instructions may run to compute the initial values of globals.
    std::uint64_t stepLimit = 100'000'000;
};

// Translates a verified module to LIL. Computes the initial values of globals on the way, which
// may run code of the module. Returns null after reporting an error.
[[nodiscard]] std::unique_ptr<lil::Module> lower(const Module& module, Diagnostics& diagnostics,
                                                 const LowerOptions& options = {});

// Checks the module first. Null also stands for a module that is not valid.
[[nodiscard]] std::unique_ptr<lil::Module>
verifyAndLower(const Module& module, Diagnostics& diagnostics, const LowerOptions& options = {});

} // namespace blitz::hil
