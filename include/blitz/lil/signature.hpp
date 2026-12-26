#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/type.hpp"

#include <cstdint>

namespace blitz::lil
{

enum class CallingConvention : std::uint8_t
{
    Auto, // Blitz picks the registers. Only for direct calls inside the module.
    C,    // The convention of the target's C compiler.
    SysV,
    Win64
};

enum class Extension : std::uint8_t
{
    None,
    Sign,
    Zero
};

enum class PassKind : std::uint8_t
{
    Direct,
    StructReturn, // Points to space for a result returned in memory.
    ByValue       // Points to a struct that the convention passes by value.
};

struct Parameter
{
    Type type;
    Extension extension = Extension::None;
    PassKind pass = PassKind::Direct;
    bool nonNull = false;
    std::uint32_t alignment = 1; // Of the struct, for the last two kinds.
    std::uint64_t size = 0;

    friend bool operator==(const Parameter&, const Parameter&) = default;
};

// Everything that a caller and a function must agree on.
struct Signature
{
    SmallVector<Parameter, 4> parameters = {};
    SmallVector<Type, 2> results = {};
    CallingConvention convention = CallingConvention::C;
    bool isVariadic = false;
    bool neverReturns = false;
    bool neverUnwinds = false;

    friend bool operator==(const Signature&, const Signature&) = default;
};

} // namespace blitz::lil
