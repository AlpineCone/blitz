#pragma once

#include "blitz/driver/build.hpp"
#include "blitz/lil/function.hpp"
#include "blitz/lil/module.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace blitz::testing
{

// Whether this machine runs the executables that Blitz makes.
#if defined(__x86_64__) && defined(__linux__)
inline constexpr bool CanRunNative = true;
#else
inline constexpr bool CanRunNative = false;
#endif

// A call that a test program makes. The arguments are constants.
struct TestCall
{
    lil::Symbol function;
    std::vector<std::uint64_t> arguments = {}; // As bits.
};

// Adds a `@main` that makes the calls and writes all their results to the standard output, with
// the same bytes for every NaN.
void addMain(lil::Module& module, std::span<const TestCall> calls);

// How a program ended and what it wrote.
struct RunResult
{
    std::string output = {};
    std::string end = {}; // `exit 0`, `signal 4` or what else happened.

    friend bool operator==(const RunResult&, const RunResult&) = default;
};

// Calls `@main` in the interpreter.
RunResult interpret(const lil::Module& module);

// Writes the executable to a temporary file and runs it.
RunResult runNative(std::span<const std::uint8_t> executable);

// The processor features to test with: none, and all that this processor has.
std::vector<std::optional<CpuFeatures>> testedFeatures();

} // namespace blitz::testing
