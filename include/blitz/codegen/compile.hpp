#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/lil/module.hpp"
#include "blitz/object/object.hpp"
#include "blitz/target/cpuFeatures.hpp"

#include <optional>

namespace blitz::codegen
{

struct CompileOptions
{
    // The processor features that the program may use. Without them, it runs on every
    // processor of the architecture.
    std::optional<CpuFeatures> features = {};
    // Gives every function and variable its own section, so that the linker can leave out
    // those that nothing uses.
    bool hasOwnSections = false;
    // Runs the work on several threads. The result does not depend on it.
    Executor* executor = nullptr;
};

// Turns a valid module into machine code in one pass, without optimizing it. Returns nothing
// after reporting an error, which happens for operations that the target cannot do yet.
[[nodiscard]] std::optional<object::Object>
compile(const lil::Module& module, Diagnostics& diagnostics, const CompileOptions& options = {});

} // namespace blitz::codegen
