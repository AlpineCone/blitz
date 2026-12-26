#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/function.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace blitz::lil
{

// The order and the dominators of the blocks that can be reached from the entry. It describes
// the function at the time of construction. All steps take linear or almost linear time.
class ControlFlow
{
public:
    explicit ControlFlow(const Function& function);

    [[nodiscard]] bool isReachable(Block block) const
    {
        return nodes[block.index()].position != unreached;
    }

    // Reachable blocks, each before the blocks it dominates.
    [[nodiscard]] std::span<const Block> reversePostorder() const { return order; }

    // The reachable blocks that lead to this one. A block with several edges appears each time.
    [[nodiscard]] std::span<const Block> predecessors(Block block) const
    {
        const Node& node = nodes[block.index()];
        return std::span<const Block>(predecessorPool)
            .subspan(node.firstPredecessor, node.predecessorCount);
    }

    // The closest block that every path to this one passes. Invalid for the entry.
    [[nodiscard]] Block immediateDominator(Block block) const
    {
        return nodes[block.index()].dominator;
    }

    // Whether every path from the entry to `inner` passes `outer`. Both must be reachable.
    // A block dominates itself.
    [[nodiscard]] bool dominates(Block outer, Block inner) const
    {
        const Node& parent = nodes[outer.index()];
        const Node& child = nodes[inner.index()];
        return parent.treeStart <= child.treeStart && child.treeEnd <= parent.treeEnd;
    }

    [[nodiscard]] std::uint32_t treeDepth(Block block) const { return nodes[block.index()].depth; }

private:
    static constexpr std::uint32_t unreached = 0xffffffff;

    struct Node
    {
        std::uint32_t position = unreached; // In reverse postorder.
        std::uint32_t firstPredecessor = 0;
        std::uint32_t predecessorCount = 0;
        Block dominator = {};
        std::uint32_t depth = 0;     // In the dominator tree.
        std::uint32_t treeStart = 0; // Encloses the numbers of everything below in the tree.
        std::uint32_t treeEnd = 0;
    };

    void findOrder(const Function& function);
    void findPredecessors(const Function& function);
    void findDominators();
    void numberTree();

    SmallVector<Node, 0> nodes;
    SmallVector<Block, 0> order;
    SmallVector<Block, 0> predecessorPool;
};

// Calls `visit(Block)` for each way out of the block.
template <typename Visit>
void forEachSuccessor(const Function& function, Block block, Visit&& visit)
{
    if (const Instruction last = function.terminator(block); last.isValid())
    {
        for (const BlockTarget& target : function.targets(last))
        {
            visit(target.block);
        }
    }
}

// Gives every floating operation a place: right after the last of its operands. The function
// must be valid.
void placeFloating(Function& function);

} // namespace blitz::lil
