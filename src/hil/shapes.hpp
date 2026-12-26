#pragma once

#include "blitz/base/hashMap.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/type.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace blitz::hil
{

// One LIL value that a HIL value consists of, and where it is in memory.
struct Leaf
{
    lil::Type type;
    std::uint64_t offset = 0;
};

// How values of a type exist while a function runs. Small ones consist of a few LIL values. The
// others are always in memory.
struct Shape
{
    bool isMemory = false;
    SmallVector<Leaf, 4> leaves = {};
    std::uint64_t size = 0;
    std::uint64_t alignment = 1;
};

// Works out the shapes of types and remembers them.
class Shapes
{
public:
    explicit Shapes(const Module& owner) : module(owner) {}

    // The reference stays valid.
    const Shape& of(Type type);

    // The LIL type of integers, floats, pointers, vectors and everything stored like them.
    // Invalid for the rest.
    [[nodiscard]] lil::Type scalar(Type type) const;

    // The number of leaves that the members before this one have.
    std::size_t firstLeaf(Type composite, std::size_t member);

private:
    static constexpr std::size_t mostLeaves = 4;

    Shape compute(Type type);
    bool addPart(Shape& shape, Type part, std::uint64_t bitOffset);

    const Module& module;
    HashMap<Type, std::size_t> known;
    std::vector<std::unique_ptr<Shape>> shapes;
};

// The type of a member of a struct, union, tuple, slice, error result or variant.
[[nodiscard]] Type partType(const Module& module, Type composite, std::size_t position);

} // namespace blitz::hil
