#pragma once

#include "blitz/lil/module.hpp"
#include "blitz/object/object.hpp"
#include "blitz/target/cpuFeatures.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace blitz::codegen
{

// A problem that keeps a function from being compiled.
struct GenerateError
{
    lil::Instruction instruction; // Invalid when it concerns the whole function.
    std::string message;
    SourceLocation location = {}; // Used when there is no instruction.
};

// The machine code of one function. References name the symbols of the module, whose numbers
// are the same in the object.
struct FunctionCode
{
    std::vector<std::uint8_t> bytes = {};
    std::vector<object::Relocation> relocations = {};
    std::vector<GenerateError> errors = {};
};

// Writes functions for one architecture. Each thread uses its own generator, which keeps its
// memory from one function to the next.
class FunctionGenerator
{
public:
    virtual ~FunctionGenerator() = default;

    virtual FunctionCode generate(const lil::Function& function) = 0;
};

// Returns null when there is no generator for the architecture yet.
std::unique_ptr<FunctionGenerator> createFastGenerator(const CpuFeatures& features);

// Code between functions, so that running into it by mistake stops the program.
[[nodiscard]] std::uint8_t paddingByte(Arch arch);

} // namespace blitz::codegen
