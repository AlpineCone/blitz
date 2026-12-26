#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/function.hpp"

#include <cstdint>
#include <span>

namespace blitz::codegen
{

// What the fast code generator has to know before it starts: the order of the blocks and how
// long each value is needed. Lifetimes are whole ranges of blocks, so they are quick to compute
// and sometimes longer than necessary.
class LivePlan
{
public:
    // Describes this function from now on. Reuses the memory from the one before.
    void begin(const lil::Function& function);

    // The reachable blocks, each after the blocks that dominate it.
    [[nodiscard]] std::span<const lil::Block> order() const { return blockOrder; }

    // The place of a block in the order. The block must be reachable.
    [[nodiscard]] std::uint32_t position(lil::Block block) const
    {
        return positions[block.index()];
    }

    // How many edges from reachable blocks lead to the block.
    [[nodiscard]] std::uint32_t edgeCount(lil::Block block) const
    {
        return edgeCounts[block.index()];
    }

    // How many operands of reachable instructions name the value.
    [[nodiscard]] std::uint32_t useCount(lil::Value value) const
    {
        return lifetimes[value.index()].uses;
    }

    // The position of the last block that needs the value.
    [[nodiscard]] std::uint32_t lastPosition(lil::Value value) const
    {
        return lifetimes[value.index()].last;
    }

    // Whether a jump back at the end of the last block may lead to more uses, so that the value
    // has to survive all of that block.
    [[nodiscard]] bool isCircular(lil::Value value) const
    {
        return lifetimes[value.index()].isCircular;
    }

private:
    static constexpr std::uint32_t unreached = 0xffffffff;
    static constexpr std::uint32_t noLoop = 0xffffffff;

    struct Lifetime
    {
        std::uint32_t uses = 0;
        std::uint32_t first = 0;
        std::uint32_t last = 0;
        bool isCircular = false;
    };

    // Blocks from the target of a backward jump to the last such jump. Loops never overlap in
    // part: they are extended until one contains the other.
    struct Loop
    {
        std::uint32_t first;
        std::uint32_t last;
        std::uint32_t parent;
    };

    void findOrder(const lil::Function& function);
    void findOrderByDepth(const lil::Function& function);
    void findLoops(const lil::Function& function);
    void findLifetimes(const lil::Function& function);
    void use(lil::Value value, std::uint32_t position);

    SmallVector<lil::Block, 32> blockOrder;
    SmallVector<std::uint32_t, 32> positions;
    SmallVector<std::uint32_t, 32> edgeCounts;
    SmallVector<Loop, 8> loops;
    SmallVector<std::uint32_t, 32> loopOf; // The innermost loop of each position.
    SmallVector<Lifetime, 0> lifetimes;
};

} // namespace blitz::codegen
