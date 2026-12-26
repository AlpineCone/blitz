#include "codegen/livePlan.hpp"

#include "blitz/lil/controlFlow.hpp"

#include <algorithm>
#include <utility>

namespace blitz::codegen
{

using lil::Block;
using lil::Value;

void LivePlan::begin(const lil::Function& function)
{
    blockOrder.clear();
    positions.clear();
    edgeCounts.clear();
    loops.clear();
    loopOf.clear();
    lifetimes.clear();
    findOrder(function);
    findLoops(function);
    findLifetimes(function);
}

// Keeps the order in which the blocks were written when every block follows one of its
// predecessors. Then it also follows all blocks that dominate it.
void LivePlan::findOrder(const lil::Function& function)
{
    positions.resize(function.blockCapacity());
    edgeCounts.resize(function.blockCapacity());
    std::ranges::fill(positions, unreached);
    SmallVector<bool, 64> isReached;
    isReached.resize(function.blockCapacity());
    isReached[function.entry().index()] = true;
    for (const Block block : function.blocks())
    {
        if (!isReached[block.index()])
        {
            findOrderByDepth(function);
            break;
        }
        blockOrder.push(block);
        lil::forEachSuccessor(function, block,
                              [&](Block successor) { isReached[successor.index()] = true; });
    }
    for (std::uint32_t position = 0; position < blockOrder.size(); ++position)
    {
        positions[blockOrder[position].index()] = position;
        lil::forEachSuccessor(function, blockOrder[position],
                              [&](Block successor) { ++edgeCounts[successor.index()]; });
    }
}

// Lists the blocks in reverse postorder, which works for every function.
void LivePlan::findOrderByDepth(const lil::Function& function)
{
    struct Visit
    {
        Block block;
        std::size_t nextTarget;
    };

    blockOrder.clear();
    SmallVector<bool, 64> isReached;
    isReached.resize(function.blockCapacity());
    SmallVector<Visit, 32> path;
    const auto enter = [&](Block block)
    {
        isReached[block.index()] = true;
        path.push({block, 0});
    };
    enter(function.entry());
    while (!path.empty())
    {
        Visit& visit = path.back();
        const auto targets = function.targets(function.terminator(visit.block));
        if (visit.nextTarget == targets.size())
        {
            blockOrder.push(visit.block);
            (void)path.pop();
            continue;
        }
        // Visiting the last target first puts the first one right behind the block.
        const Block next = targets[targets.size() - ++visit.nextTarget].block;
        if (!isReached[next.index()])
        {
            enter(next);
        }
    }
    std::ranges::reverse(blockOrder);
}

void LivePlan::findLoops(const lil::Function& function)
{
    // The last jump back to each position.
    SmallVector<std::uint32_t, 32> lastJump;
    lastJump.resize(blockOrder.size());
    bool hasLoops = false;
    for (std::uint32_t position = 0; position < blockOrder.size(); ++position)
    {
        lil::forEachSuccessor(function, blockOrder[position], [&](Block successor)
        {
            const std::uint32_t target = positions[successor.index()];
            if (target <= position)
            {
                lastJump[target] = position + 1; // Zero stands for no jump.
                hasLoops = true;
            }
        });
    }
    loopOf.resize(blockOrder.size());
    std::ranges::fill(loopOf, noLoop);
    if (!hasLoops)
    {
        return;
    }
    std::uint32_t current = noLoop;
    for (std::uint32_t position = 0; position < blockOrder.size(); ++position)
    {
        while (current != noLoop && loops[current].last < position)
        {
            current = loops[current].parent;
        }
        if (lastJump[position] != 0)
        {
            const std::uint32_t last = lastJump[position] - 1;
            for (std::uint32_t outer = current; outer != noLoop; outer = loops[outer].parent)
            {
                loops[outer].last = std::max(loops[outer].last, last);
            }
            loops.push({.first = position, .last = last, .parent = current});
            current = static_cast<std::uint32_t>(loops.size() - 1);
        }
        loopOf[position] = current;
    }
}

void LivePlan::use(Value value, std::uint32_t position)
{
    Lifetime& lifetime = lifetimes[value.index()];
    ++lifetime.uses;
    std::uint32_t last = position;
    bool isCircular = false;
    // A loop that starts after the definition may come back to this use.
    for (std::uint32_t loop = loopOf[position];
         loop != noLoop && loops[loop].first > lifetime.first; loop = loops[loop].parent)
    {
        last = loops[loop].last;
        isCircular = true;
    }
    if (last >= lifetime.last)
    {
        lifetime.isCircular = isCircular || (lifetime.isCircular && last == lifetime.last);
        lifetime.last = last;
    }
}

void LivePlan::findLifetimes(const lil::Function& function)
{
    lifetimes.resize(function.valueCapacity());
    for (std::uint32_t position = 0; position < blockOrder.size(); ++position)
    {
        const Block block = blockOrder[position];
        const std::uint32_t loop = loopOf[position];
        const bool isLoopStart = loop != noLoop && loops[loop].first == position;
        for (const Value parameter : function.parameters(block))
        {
            // Jumps back to the block write its parameters, so these keep their place.
            lifetimes[parameter.index()] = {.first = position,
                                            .last = isLoopStart ? loops[loop].last : position,
                                            .isCircular = isLoopStart};
        }
        for (const lil::Instruction instruction : function.instructions(block))
        {
            for (const Value operand : function.operands(instruction))
            {
                use(operand, position);
            }
            for (const Value result : function.results(instruction))
            {
                lifetimes[result.index()] = {.first = position, .last = position};
            }
        }
    }
}

} // namespace blitz::codegen
