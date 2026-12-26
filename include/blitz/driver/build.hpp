#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/lil/module.hpp"
#include "blitz/link/link.hpp"
#include "blitz/target/cpuFeatures.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace blitz::hil
{
class Module;
} // namespace blitz::hil

namespace blitz
{

struct BuildOptions
{
    // The processor features that the program may use. Without them, it runs on every
    // processor of the architecture.
    std::optional<CpuFeatures> features = {};
    bool strip = false; // Leaves symbol names out of an executable.
    // Objects and archives with functions that an executable uses.
    std::span<const link::LinkInput> inputs = {};
    // Runs the work on several threads. The result does not depend on it.
    Executor* executor = nullptr;
};

// Compiles a valid module to an object file for other linkers. Returns nothing after reporting
// an error.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
buildObject(const lil::Module& module, Diagnostics& diagnostics, const BuildOptions& options = {});

// Compiles a valid module to a static executable that starts with its function `main`. It uses
// no other tools and no C library. The few library functions of runtimeLibrary.cpp are added
// if the module declares and uses them.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
buildExecutable(const lil::Module& module, Diagnostics& diagnostics,
                const BuildOptions& options = {});

// The same for HIL. These check the module first.

[[nodiscard]] std::optional<std::vector<std::uint8_t>>
buildObject(const hil::Module& module, Diagnostics& diagnostics, const BuildOptions& options = {});
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
buildExecutable(const hil::Module& module, Diagnostics& diagnostics,
                const BuildOptions& options = {});

} // namespace blitz
