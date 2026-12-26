#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/signature.hpp"
#include "hil/shapes.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace blitz::hil
{

enum class PassMode : std::uint8_t
{
    Leaves, // Each LIL value on its own.
    Pieces, // The bytes of a struct in registers.
    Pointer // The address of a copy, or of the space for a result.
};

struct PassPlan
{
    PassMode mode = PassMode::Leaves;
    SmallVector<Leaf, 2> pieces = {};
};

// How the values of a call travel between the caller and the function.
struct CallInterface
{
    lil::Signature signature = {};
    SmallVector<PassPlan, 8> parameters = {}; // Including the extra arguments of this call.
    PassPlan result = {}; // With a pointer, the first LIL parameter is the space for it.
    std::optional<std::string> problem = {}; // Why the call cannot be translated yet.
};

// Without `isC`, both sides belong to the module, and values travel as they are. `extras` are
// the types of the arguments that a variadic function takes beyond its parameters.
[[nodiscard]] CallInterface makeInterface(const Module& module, Shapes& shapes, Type function,
                                          bool isC, std::span<const Type> extras = {});

} // namespace blitz::hil
