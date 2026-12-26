#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/signature.hpp"
#include "blitz/target/dataLayout.hpp"
#include "blitz/target/target.hpp"

#include <cstddef>
#include <cstdint>

namespace blitz::codegen
{

// Whether values of the type have to be split.
[[nodiscard]] bool isSplit(lil::Type type);

// The types of the parts of a value: lane by lane, and the words of an integer or of the bits
// of a float lowest first.
[[nodiscard]] SmallVector<lil::Type, 8> partTypes(lil::Type type);

enum class PassForm : std::uint8_t
{
    Parts,  // One after the other.
    Whole,  // As one value that code can move but not split, such as an `f128`.
    Memory, // The address of its content. For results, only all together.
};

struct Passing
{
    PassForm form = PassForm::Parts;
    lil::Type whole = {};
};

// A signature without types that have to be split, and how to get there. Whole values are the
// exception.
struct SplitSignature
{
    lil::Signature signature = {};
    SmallVector<Passing, 4> parameters = {}; // For each original parameter.
    SmallVector<Passing, 2> results = {};
    // The first parameter is an address for all results, which stand there like the members of a
    // struct.
    bool hasResultsInMemory = false;
    std::uint64_t resultSize = 0;
};

// With a C convention, all values travel the way the C compiler of the target passes `__int128`,
// `_BitInt`, vectors and unusual floats.
[[nodiscard]] SplitSignature splitSignature(const lil::Signature& signature, const Target& target);

// Finds out which arguments still fit into registers.
class ArgumentCounter
{
public:
    explicit ArgumentCounter(const Target& target);

    // Whether all the parts fit. If so, they are taken.
    bool take(const SmallVector<lil::Type, 8>& parts);

    // How C passes the next argument.
    Passing next(lil::Type type);

private:
    Arch arch;
    std::size_t generalLeft;
    std::size_t vectorLeft;
};

} // namespace blitz::codegen
