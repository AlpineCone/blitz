#pragma once

#include "blitz/lil/function.hpp"
#include "blitz/lil/module.hpp"
#include "blitz/target/cpuFeatures.hpp"
#include "codegen/backend.hpp"
#include "codegen/runtimeFunctions.hpp"

#include <vector>

namespace blitz::codegen
{

// Rewrites functions so that they only use types that processors have: integers of up to 64 bits
// `f32`, `f64` and pointers. A wide integer becomes several words, a vector its lanes, and any
// other float the integer with its bits. Calls to the runtime library do what would take too
// much code.
class Legalizer
{
public:
    Legalizer(const lil::Module& source, const CpuFeatures& features);

    // Whether the function has to be rewritten.
    [[nodiscard]] static bool isNeeded(const lil::Function& function, const CpuFeatures& features);

    struct Legalized
    {
        lil::Function function;
        std::vector<GenerateError> errors; // They name instructions of the original.
    };

    // Safe to call for different functions at the same time. No operation of the function may
    // float.
    [[nodiscard]] Legalized legalize(const lil::Function& function) const;

    // Declares everything that rewritten functions refer to, with the rewritten signatures. The
    // symbols of the source keep their numbers, and the runtime functions follow.
    [[nodiscard]] const lil::Module& module() const { return declarations; }

private:
    bool hasFma;
    lil::Module declarations;
    RuntimeSymbols runtime;
};

} // namespace blitz::codegen
