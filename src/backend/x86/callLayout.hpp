#pragma once

#include "backend/x86/register.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/lil/signature.hpp"

#include <cstdint>
#include <span>

namespace blitz::x86
{

// Where a parameter or a result travels: in a register, or in memory that the caller provides.
struct Place
{
    Register reg = Register::None;
    std::uint32_t stackOffset = 0; // From the lowest address of the arguments in memory.
    bool isX87 = false;            // At the top of the x87 stack, as C returns an `f80`.

    [[nodiscard]] bool isInMemory() const { return reg == Register::None && !isX87; }
};

struct CallLayout
{
    SmallVector<Place, 8> parameters;
    SmallVector<Place, 2> results;
    std::uint32_t stackSize = 0; // A multiple of 16.
    unsigned vectorCount = 0;    // Vector registers used for arguments.
    bool hasTooManyResults = false;
};

// Follows the System V rules, extended to more than two results. `extraTypes` are the arguments
// of a variadic call beyond the parameters.
CallLayout layoutCall(const lil::Signature& signature, std::span<const lil::Type> extraTypes = {});

} // namespace blitz::x86
