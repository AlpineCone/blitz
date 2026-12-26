#include "backend/x86/callLayout.hpp"

#include "blitz/target/dataLayout.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace blitz::x86
{
namespace
{

using enum Register;

constexpr std::array GeneralParameters = {Rdi, Rsi, Rdx, Rcx, R8, R9};
constexpr std::size_t VectorParameterCount = 8;
// C uses the first two. The others let one function return more values.
constexpr std::array GeneralResults = {Rax, Rdx, Rcx, Rsi, Rdi, R8, R9, R10, R11};
constexpr std::size_t VectorResultCount = 16;
constexpr lil::Type LongDouble = lil::Type::floatingPoint(FloatKind::F80);

Register vectorRegister(std::size_t number)
{
    return static_cast<Register>(static_cast<std::size_t>(Xmm0) + number);
}

} // namespace

CallLayout layoutCall(const lil::Signature& signature, std::span<const lil::Type> extraTypes)
{
    CallLayout layout;
    std::size_t generalCount = 0;
    std::uint64_t stackSize = 0;
    const auto addToStack = [&](std::uint64_t size, std::uint64_t alignment)
    {
        stackSize = alignTo(stackSize, std::max<std::uint64_t>(alignment, 8));
        layout.parameters.push({.stackOffset = static_cast<std::uint32_t>(stackSize)});
        stackSize += alignTo(size, 8);
    };
    const auto addValue = [&](lil::Type type)
    {
        const std::uint64_t size = type.isFloat() && type.elementBits(64) > 64 ? 16 : 8;
        if (type == LongDouble)
        {
            addToStack(size, size);
        }
        else if (type.isFloat() && layout.vectorCount < VectorParameterCount)
        {
            layout.parameters.push({.reg = vectorRegister(layout.vectorCount++)});
        }
        else if (!type.isFloat() && generalCount < GeneralParameters.size())
        {
            layout.parameters.push({.reg = GeneralParameters[generalCount++]});
        }
        else
        {
            addToStack(size, size);
        }
    };
    for (const lil::Parameter& parameter : signature.parameters)
    {
        if (parameter.pass == lil::PassKind::ByValue)
        {
            addToStack(parameter.size, parameter.alignment);
        }
        else
        {
            addValue(parameter.type);
        }
    }
    for (const lil::Type type : extraTypes)
    {
        addValue(type);
    }
    layout.stackSize = static_cast<std::uint32_t>(alignTo(stackSize, 16));

    std::size_t generalResults = 0;
    std::size_t vectorResults = 0;
    bool usesX87 = false;
    for (const lil::Type type : signature.results)
    {
        if (type == LongDouble)
        {
            layout.hasTooManyResults |= usesX87;
            usesX87 = true;
            layout.results.push({.isX87 = true});
            continue;
        }
        std::size_t& count = type.isFloat() ? vectorResults : generalResults;
        if (count == (type.isFloat() ? VectorResultCount : GeneralResults.size()))
        {
            layout.hasTooManyResults = true;
            break;
        }
        const Register reg = type.isFloat() ? vectorRegister(count) : GeneralResults[count];
        layout.results.push({.reg = reg});
        ++count;
    }
    return layout;
}

} // namespace blitz::x86
