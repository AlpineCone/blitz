#pragma once

#include "blitz/lil/module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace blitz::codegen
{

// Functions of the runtime library (src/runtime) that do what no short code can. Wide integers
// are arrays of 64-bit words with the lowest one first.
enum class RuntimeFunction : std::uint8_t
{
    Multiply,     // (result, left, right, count, resultCount): the low words of the product.
    Divide,       // (quotient, remainder, left, right, count)
    Divide128,    // The quotient of two integers, each in two registers.
    Remainder128, // The remainder.
    WordsToF32,   // (words, count)
    WordsToF64,   // (words, count)
    F64ToWords    // (value, words, count): for values from 0 that fit.
};

inline constexpr std::size_t RuntimeFunctionCount =
    static_cast<std::size_t>(RuntimeFunction::F64ToWords) + 1;

[[nodiscard]] std::string_view runtimeName(RuntimeFunction function);

// The symbols of the runtime functions in a module.
class RuntimeSymbols
{
public:
    // Declares the functions that the module does not have.
    explicit RuntimeSymbols(lil::Module& module);

    [[nodiscard]] lil::Symbol operator[](RuntimeFunction function) const
    {
        return symbols[static_cast<std::size_t>(function)];
    }

private:
    std::array<lil::Symbol, RuntimeFunctionCount> symbols;
};

} // namespace blitz::codegen
