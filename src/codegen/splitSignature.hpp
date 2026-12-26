#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/signature.hpp"
#include "blitz/target/target.hpp"

#include <cstddef>
#include <cstdint>

namespace blitz::codegen
{

// Whether values of the type have to be split.
[[nodiscard]] bool isSplit(lil::Type type);

// The types of the parts of a value: lane by lane, and the words of an integer lowest first.
[[nodiscard]] SmallVector<lil::Type, 8> partTypes(lil::Type type);

// A signature without types that have to be split, and how to get there.
struct SplitSignature
{
    lil::Signature signature = {};
    // For each original parameter, whether the caller passes the address of its words.
    SmallVector<bool, 4> isInMemory = {};
    // The first parameter is the address for all results, whose parts take 8 bytes each.
    bool hasResultsInMemory = false;
    // Not every convention has rules for vectors yet.
    lil::Type unsupported = {};
};

// Integers travel the way the C compiler of the target passes `__int128` and `_BitInt`.
[[nodiscard]] SplitSignature splitSignature(const lil::Signature& signature, const Target& target);

// How to pass an argument of a variadic function that the signature does not name.
class ArgumentCounter
{
public:
    explicit ArgumentCounter(const Target& target);

    // Whether all the parts still fit into registers. If so, they are taken.
    bool take(const SmallVector<lil::Type, 8>& parts);

private:
    std::size_t generalLeft;
    std::size_t vectorLeft;
};

} // namespace blitz::codegen
