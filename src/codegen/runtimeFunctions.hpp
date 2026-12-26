#pragma once

#include "blitz/lil/module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace blitz::codegen
{

// Functions of the runtime library (src/runtime) that do what no short code can. Wide integers
// are arrays of 64-bit words with the lowest one first. Floats are bits in two words, together
// with the number of their FloatKind.
enum class RuntimeFunction : std::uint8_t
{
    Multiply,         // (result, left, right, count, resultCount): the low words of the product.
    Divide,           // (quotient, remainder, left, right, count)
    Divide128,        // The quotient of two integers, each in two registers.
    Remainder128,     // The remainder.
    FloatAdd,         // (kind, a, b)
    FloatMultiply,    // (kind, a, b)
    FloatDivide,      // (kind, a, b)
    FloatRemainder,   // (kind, a, b)
    FloatMultiplyAdd, // (kind, operands): all three are in memory.
    FloatSquareRoot,  // (kind, a)
    FloatRound,       // (kind, a, mode)
    FloatCompare,     // (kind, a, b): 1 for less, 2 for equal, 4 for greater, 8 for unordered.
    FloatLimit,       // (kind, a, b, wantsLarger, prefersNumbers): the smaller or larger one.
    FloatConvert,     // (from, to, a)
    FloatClass,       // (kind, a): one of the bits of FloatClass.
    FloatFromWords,   // (kind, words, count, isNegative)
    FloatToWords      // (kind, a, words, width, isSigned): whether the number fits.
};

inline constexpr std::size_t RuntimeFunctionCount =
    static_cast<std::size_t>(RuntimeFunction::FloatToWords) + 1;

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
