#include "blitz/lil/controlFlow.hpp"

#include <algorithm>
#include <utility>

namespace blitz::lil
{

ControlFlow::ControlFlow(const Function& function)
{
    nodes.resize(function.blockCapacity());
    if (function.isDeclaration())
    {
        return;
    }
    findOrder(function);
    findPredecessors(function);
    findDominators();
    numberTree();
}

void ControlFlow::findOrder(const Function& function)
{
    struct Visit
    {
        Block block;
        std::uint32_t remaining; // Successors that were not looked at yet.
    };

    const auto successors = [&](Block block)
    {
        const Instruction last = function.terminator(block);
        return last.isValid() ? function.targets(last) : std::span<const BlockTarget>();
    };
    SmallVector<Visit, 32> stack;
    const auto enter = [&](Block block)
    {
        nodes[block.index()].position = 0; // Marks the block as seen.
        stack.push(
            {.block = block, .remaining = static_cast<std::uint32_t>(successors(block).size())});
    };
    enter(function.entry());
    while (!stack.empty())
    {
        // Going through the successors backward puts the first one first in the final order.
        Visit& visit = stack.back();
        if (visit.remaining == 0)
        {
            order.push(visit.block);
            stack.pop();
            continue;
        }
        const Block successor = successors(visit.block)[--visit.remaining].block;
        if (!isReachable(successor))
        {
            enter(successor);
        }
    }
    std::ranges::reverse(order);
    for (std::size_t position = 0; position < order.size(); ++position)
    {
        nodes[order[position].index()].position = static_cast<std::uint32_t>(position);
    }
}

void ControlFlow::findPredecessors(const Function& function)
{
    for (const Block block : order)
    {
        forEachSuccessor(function, block,
                         [&](Block target) { ++nodes[target.index()].predecessorCount; });
    }
    std::uint32_t total = 0;
    for (const Block block : order)
    {
        Node& node = nodes[block.index()];
        node.firstPredecessor = total;
        total += std::exchange(node.predecessorCount, 0);
    }
    predecessorPool.resize(total);
    for (const Block block : order)
    {
        forEachSuccessor(function, block, [&](Block target)
        {
            Node& node = nodes[target.index()];
            predecessorPool[node.firstPredecessor + node.predecessorCount++] = block;
        });
    }
}

// The algorithm of Cooper, Harvey and Kennedy, "A Simple, Fast Dominance Algorithm".
void ControlFlow::findDominators()
{
    const auto meet = [&](Block left, Block right)
    {
        while (left != right)
        {
            const bool leftIsLater = nodes[left.index()].position > nodes[right.index()].position;
            Block& later = leftIsLater ? left : right;
            later = nodes[later.index()].dominator;
        }
        return left;
    };
    const Block entry = order[0];
    nodes[entry.index()].dominator = entry;
    for (bool changed = true; changed;)
    {
        changed = false;
        for (std::size_t position = 1; position < order.size(); ++position)
        {
            Block dominator;
            for (const Block predecessor : predecessors(order[position]))
            {
                if (nodes[predecessor.index()].dominator.isValid())
                {
                    dominator = dominator.isValid() ? meet(dominator, predecessor) : predecessor;
                }
            }
            Node& node = nodes[order[position].index()];
            changed |= node.dominator != dominator;
            node.dominator = dominator;
        }
    }
    nodes[entry.index()].dominator = {};
}

void ControlFlow::numberTree()
{
    // Dominators come first in the order, so sizes flow backward and numbers flow forward.
    SmallVector<std::uint32_t, 0> sizes;
    sizes.resize(order.size());
    for (std::size_t position = order.size(); position-- > 0;)
    {
        const Block dominator = nodes[order[position].index()].dominator;
        sizes[position] += 1;
        if (dominator.isValid())
        {
            sizes[nodes[dominator.index()].position] += sizes[position];
        }
    }
    SmallVector<std::uint32_t, 0> nextNumber;
    nextNumber.resize(order.size());
    for (std::size_t position = 0; position < order.size(); ++position)
    {
        Node& node = nodes[order[position].index()];
        if (node.dominator.isValid())
        {
            const Node& parent = nodes[node.dominator.index()];
            node.depth = parent.depth + 1;
            node.treeStart = nextNumber[parent.position];
            nextNumber[parent.position] += sizes[position];
        }
        node.treeEnd = node.treeStart + sizes[position];
        nextNumber[position] = node.treeStart + 1;
    }
}

namespace
{

// Finds the place of each floating operation.
class Placement
{
public:
    explicit Placement(Function& target) : function(target), flow(target)
    {
        anchors.resize(function.instructionCapacity());
        following.resize(function.instructionCapacity());
        numbers.resize(function.instructionCapacity());
        starts.resize(function.blockCapacity());
        for (const Block block : function.blocks())
        {
            std::uint32_t number = 0;
            for (const Instruction instruction : function.instructions(block))
            {
                numbers[instruction.index()] = ++number;
                following[instruction.index()] = function.next(instruction);
            }
            starts[block.index()] = function.firstInstruction(block);
        }
    }

    void run()
    {
        SmallVector<Instruction, 32> stack;
        for (std::size_t index = 0; index < function.instructionCapacity(); ++index)
        {
            if (isWaiting(Instruction(index)))
            {
                stack.push(Instruction(index));
            }
            while (!stack.empty())
            {
                const Instruction instruction = stack.back();
                if (!isWaiting(instruction))
                {
                    stack.pop();
                }
                else if (!pushWaitingOperands(instruction, stack))
                {
                    place(instruction);
                    stack.pop();
                }
            }
        }
    }

private:
    // A place right after an original instruction, or at the start of a block.
    struct Anchor
    {
        Block block;
        Instruction after;
    };

    [[nodiscard]] bool isWaiting(Instruction instruction) const
    {
        return function.isFloating(instruction);
    }

    bool pushWaitingOperands(Instruction instruction, SmallVector<Instruction, 32>& stack) const
    {
        const std::size_t before = stack.size();
        for (const Value operand : function.operands(instruction))
        {
            if (function.data(operand).kind == ValueKind::Result &&
                isWaiting(function.definition(operand)))
            {
                stack.push(function.definition(operand));
            }
        }
        return stack.size() != before;
    }

    [[nodiscard]] Anchor anchorOf(Value value) const
    {
        const ValueData& data = function.data(value);
        if (data.kind == ValueKind::Parameter)
        {
            return {.block = Block(data.owner), .after = {}};
        }
        if (data.kind == ValueKind::Result)
        {
            const Instruction definition(data.owner);
            const Anchor& anchor = anchors[definition.index()];
            return anchor.block.isValid()
                       ? anchor
                       : Anchor{.block = function.block(definition), .after = definition};
        }
        return {.block = function.entry(), .after = {}};
    }

    [[nodiscard]] bool isLater(const Anchor& left, const Anchor& right) const
    {
        if (left.block != right.block)
        {
            return !flow.isReachable(left.block) ||
                   (flow.isReachable(right.block) &&
                    flow.treeDepth(left.block) > flow.treeDepth(right.block));
        }
        const auto numberOf = [&](Instruction instruction)
        { return instruction.isValid() ? numbers[instruction.index()] : 0; };
        return numberOf(left.after) > numberOf(right.after);
    }

    void place(Instruction instruction)
    {
        Anchor latest{.block = function.entry(), .after = {}};
        for (const Value operand : function.operands(instruction))
        {
            if (const Anchor anchor = anchorOf(operand); isLater(anchor, latest))
            {
                latest = anchor;
            }
        }
        anchors[instruction.index()] = latest;
        // Inserting before the next original instruction keeps operands ahead of their users.
        function.insertBefore(latest.after.isValid() ? following[latest.after.index()]
                                                     : starts[latest.block.index()],
                              instruction);
    }

    Function& function;
    ControlFlow flow;
    SmallVector<Anchor, 0> anchors; // Of the operations placed here.
    SmallVector<Instruction, 0> following;
    SmallVector<std::uint32_t, 0> numbers; // Positions of the original instructions, from 1.
    SmallVector<Instruction, 0> starts;    // The first original instruction of each block.
};

} // namespace

void placeFloating(Function& function)
{
    if (function.hasFloating())
    {
        Placement(function).run();
    }
}

} // namespace blitz::lil
