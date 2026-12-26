#include "hil/functionLowering.hpp"

#include <algorithm>
#include <utility>

// Variables, and the points where ways through the code meet.
namespace blitz::hil
{
namespace
{

// The variable that an assignment to the place changes, if it changes one directly.
Node rootOf(const Body& body, const TypeTable& types, Node place)
{
    while (body.kind(place) == NodeKind::Member || body.kind(place) == NodeKind::Element ||
           body.kind(place) == NodeKind::Rule)
    {
        const Node base = body.child(place, 0);
        const TypeKind kind = types.kind(body.type(base));
        if (body.kind(place) == NodeKind::Element &&
            (kind == TypeKind::Pointer || kind == TypeKind::Slice))
        {
            return base;
        }
        place = base;
    }
    return place;
}

} // namespace

bool FunctionLowering::isInMemory(Local local)
{
    const LocalData& data = body.data(local);
    return data.isAddressTaken || shapeOf(data.type).isMemory;
}

// Finds what each loop assigns, before any code is made.
void FunctionLowering::scan(Node node)
{
    const NodeData& item = body.data(node);
    const bool isLoop = item.kind >= NodeKind::While && item.kind <= NodeKind::ForRange;
    if (isLoop)
    {
        loopAssignments[item.number].first = assignments.size();
    }
    if (item.kind == NodeKind::Assign || item.kind == NodeKind::Update)
    {
        const Node root = rootOf(body, types, body.child(node, 0));
        if (body.kind(root) == NodeKind::Variable && !isInMemory(body.local(root)))
        {
            assignments.push_back(body.local(root));
        }
    }
    if (item.kind == NodeKind::Is)
    {
        // Several ways may lead to code that uses these.
        for (const Node part : body.children(node).subspan(1))
        {
            LocalState& state = locals[body.local(part).index()];
            state.isReserved = true;
            state.firstVariable =
                addVariables(shapeOf(body.data(body.local(part)).type).leaves.size());
        }
    }
    for (const Node child : body.children(node))
    {
        scan(child);
    }
    if (isLoop)
    {
        loopAssignments[item.number].last = assignments.size();
    }
}

std::uint32_t FunctionLowering::addVariables(std::size_t count)
{
    const auto first = static_cast<std::uint32_t>(variables.size());
    variables.resize(variables.size() + count);
    seen.resize(variables.size());
    positions.resize(variables.size());
    return first;
}

void FunctionLowering::setVariable(std::uint32_t variable, lil::Value value)
{
    if (isReachable && variables[variable] != value)
    {
        log.push_back({.variable = variable, .value = variables[variable]});
        variables[variable] = value;
    }
}

void FunctionLowering::undo(std::size_t mark)
{
    while (log.size() > mark)
    {
        variables[log.back().variable] = log.back().value;
        log.pop_back();
    }
}

FunctionLowering::Join FunctionLowering::makeJoin() const
{
    return {.logStart = log.size(), .variableLimit = static_cast<std::uint32_t>(variables.size())};
}

std::uint32_t FunctionLowering::addExit(lil::Value condition, std::size_t targetCount)
{
    std::uint32_t position = 0;
    if (freeExits.empty())
    {
        position = static_cast<std::uint32_t>(exits.size());
        exits.emplace_back();
    }
    else
    {
        position = freeExits.back();
        freeExits.pop_back();
    }
    Exit& exit = exits[position];
    exit = {.block = builder.block(),
            .condition = condition,
            .openTargets = static_cast<std::uint32_t>(targetCount)};
    exit.targets.resize(targetCount);
    return position;
}

// Notes what changed since the join was made.
void FunctionLowering::addEdge(Join& join, std::uint32_t exit, std::size_t target)
{
    Edge& edge = join.edges.emplace();
    edge.exit = exit;
    edge.target = static_cast<std::uint32_t>(target);
    ++seenMark;
    for (std::size_t index = join.logStart; index < log.size(); ++index)
    {
        const std::uint32_t variable = log[index].variable;
        if (seen[variable] != seenMark)
        {
            seen[variable] = seenMark;
            // The first entry holds the value from before.
            if (variables[variable] != log[index].value)
            {
                edge.changes.push({.variable = variable, .value = variables[variable]});
            }
        }
    }
}

void FunctionLowering::setUnreachable()
{
    isReachable = false;
    builder.setBlock(deadBlock);
}

void FunctionLowering::jumpTo(Join& join)
{
    if (isReachable)
    {
        addEdge(join, addExit({}, 1), 0);
        setUnreachable();
    }
}

void FunctionLowering::branchTo(lil::Value condition, Join& whenTrue, Join& whenFalse)
{
    if (!isReachable)
    {
        return;
    }
    if (const auto known = function.constantBits(condition))
    {
        jumpTo(known->isZero() ? whenFalse : whenTrue);
        return;
    }
    const std::uint32_t exit = addExit(condition, 2);
    addEdge(whenTrue, exit, 0);
    addEdge(whenFalse, exit, 1);
    setUnreachable();
}

void FunctionLowering::finishExit(Exit& exit)
{
    const lil::Block current = builder.block();
    builder.setBlock(exit.block);
    SmallVector<lil::TargetOperands, 4> targets;
    for (const ExitTarget& target : exit.targets)
    {
        targets.push({.block = target.block,
                      .arguments = {target.arguments.data(), target.arguments.size()},
                      .caseValue = target.caseValue});
    }
    if (!exit.condition.isValid())
    {
        builder.jump(targets[0].block, targets[0].arguments);
    }
    else if (exit.isSwitch)
    {
        builder.switchOn(exit.condition, targets);
    }
    else
    {
        builder.branch(exit.condition, targets[0], targets[1]);
    }
    builder.setBlock(current);
    freeExits.push_back(static_cast<std::uint32_t>(&exit - exits.data()));
}

// Continues where the ways meet.
void FunctionLowering::bind(Join& join)
{
    undo(join.logStart);
    if (join.edges.empty())
    {
        setUnreachable();
        return;
    }
    isReachable = true;
    if (join.edges.size() > 1)
    {
        mergeEdges(join);
        return;
    }
    const Edge& edge = join.edges[0];
    Exit& exit = exits[edge.exit];
    if (!exit.condition.isValid())
    {
        // The code simply goes on.
        builder.setBlock(exit.block);
        freeExits.push_back(edge.exit);
    }
    else
    {
        const lil::Block block = function.addBlock();
        exit.targets[edge.target].block = block;
        if (--exit.openTargets == 0)
        {
            finishExit(exit);
        }
        builder.setBlock(block);
    }
    for (const Change& change : edge.changes)
    {
        setVariable(change.variable, change.value);
    }
}

void FunctionLowering::mergeEdges(Join& join)
{
    // All variables that changed on some way, and their values on each way.
    SmallVector<std::uint32_t, 16> changed;
    ++seenMark;
    for (const Edge& edge : join.edges)
    {
        for (const Change& change : edge.changes)
        {
            if (seen[change.variable] != seenMark && change.variable < join.variableLimit)
            {
                seen[change.variable] = seenMark;
                positions[change.variable] = static_cast<std::uint32_t>(changed.size());
                changed.push(change.variable);
            }
        }
    }
    const std::size_t edgeCount = join.edges.size();
    std::vector<lil::Value> values(changed.size() * edgeCount);
    for (std::size_t index = 0; index < changed.size(); ++index)
    {
        std::fill_n(values.begin() + static_cast<std::ptrdiff_t>(index * edgeCount), edgeCount,
                    variables[changed[index]]);
    }
    for (std::size_t index = 0; index < edgeCount; ++index)
    {
        for (const Change& change : join.edges[index].changes)
        {
            if (change.variable < join.variableLimit)
            {
                values[positions[change.variable] * edgeCount + index] = change.value;
            }
        }
    }
    const lil::Block block = function.addBlock();
    for (std::size_t index = 0; index < changed.size(); ++index)
    {
        const std::span<const lil::Value> ways =
            std::span(values).subspan(index * edgeCount, edgeCount);
        if (std::ranges::any_of(ways, [](lil::Value value) { return !value.isValid(); }))
        {
            // Without a value on some way, nothing reads the variable from here on.
            continue;
        }
        lil::Value merged = ways[0];
        if (std::ranges::any_of(ways, [&](lil::Value value) { return value != merged; }))
        {
            merged = function.addParameter(block, function.type(ways[0]));
            for (std::size_t way = 0; way < edgeCount; ++way)
            {
                const Edge& edge = join.edges[way];
                exits[edge.exit].targets[edge.target].arguments.push(ways[way]);
            }
        }
        setVariable(changed[index], merged);
    }
    for (const Edge& edge : join.edges)
    {
        Exit& exit = exits[edge.exit];
        exit.targets[edge.target].block = block;
        if (--exit.openTargets == 0)
        {
            finishExit(exit);
        }
    }
    builder.setBlock(block);
}

FunctionLowering::LoopHeader FunctionLowering::openLoop(Loop loop,
                                                        std::span<const std::uint32_t> counters)
{
    LoopHeader header;
    header.variables.append(counters);
    ++seenMark;
    const Range range = loopAssignments[loop.index()];
    for (std::size_t index = range.first; index < range.last; ++index)
    {
        const Local local = assignments[index];
        const std::uint32_t first = locals[local.index()].firstVariable;
        const std::size_t count = shapeOf(body.data(local).type).leaves.size();
        // Variables that are declared in the loop have no value yet.
        for (std::size_t leaf = 0; leaf < count; ++leaf)
        {
            const auto variable = static_cast<std::uint32_t>(first + leaf);
            const bool isDeclared = locals[local.index()].isDeclared;
            if (isDeclared && variables[variable].isValid() && seen[variable] != seenMark)
            {
                seen[variable] = seenMark;
                header.variables.push(variable);
            }
        }
    }
    header.block = function.addBlock();
    SmallVector<lil::Value, 8> arguments;
    SmallVector<lil::Value, 8> parameters;
    for (const std::uint32_t variable : header.variables)
    {
        arguments.push(variables[variable]);
        parameters.push(function.addParameter(header.block, function.type(variables[variable])));
    }
    builder.jump(header.block, arguments);
    builder.setBlock(header.block);
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        setVariable(header.variables[index], parameters[index]);
    }
    return header;
}

void FunctionLowering::repeatLoop(const LoopHeader& header)
{
    if (!isReachable)
    {
        return;
    }
    SmallVector<lil::Value, 8> arguments;
    for (const std::uint32_t variable : header.variables)
    {
        arguments.push(variables[variable]);
    }
    builder.jump(header.block, arguments);
    setUnreachable();
}

void FunctionLowering::trapUnless(lil::Value condition, lil::TrapReason reason)
{
    if (!isReachable)
    {
        return;
    }
    if (const auto known = function.constantBits(condition); known && !known->isZero())
    {
        return;
    }
    const auto index = static_cast<std::size_t>(reason);
    if (index >= trapBlocks.size())
    {
        trapBlocks.resize(index + 1);
    }
    const lil::Block current = builder.block();
    if (!trapBlocks[index].isValid())
    {
        trapBlocks[index] = function.addBlock();
        builder.setBlock(trapBlocks[index]);
        builder.trap(reason);
        builder.setBlock(current);
    }
    const lil::Block next = function.addBlock();
    builder.branch(condition, {.block = next}, {.block = trapBlocks[index]});
    builder.setBlock(next);
}

void FunctionLowering::lowerCondition(Node node, Join& whenTrue, Join& whenFalse)
{
    if (!isReachable)
    {
        return;
    }
    builder.setLocation(body.location(node));
    const auto children = body.children(node);
    switch (body.kind(node))
    {
    case NodeKind::Bool:
        jumpTo(body.data(node).number != 0 ? whenTrue : whenFalse);
        return;
    case NodeKind::Unary:
        lowerCondition(children[0], whenFalse, whenTrue);
        return;
    case NodeKind::And:
    case NodeKind::Or:
    {
        const bool isAnd = body.kind(node) == NodeKind::And;
        Join middle = makeJoin();
        lowerCondition(children[0], isAnd ? middle : whenTrue, isAnd ? whenFalse : middle);
        bind(middle);
        lowerCondition(children[1], whenTrue, whenFalse);
        return;
    }
    case NodeKind::Is:
    {
        const Type type = typeOf(children[0]);
        const std::uint64_t position = body.data(node).number;
        if (position == NotNull)
        {
            const Leaves pointer = lowerValue(children[0]);
            const Local local = body.local(children[1]);
            declareLocal(local);
            setLocal(local, pointer);
            const lil::Value null = function.nullPointer(function.type(pointer[0]));
            branchTo(builder.compare(lil::IntPredicate::NotEqual, pointer[0], null), whenTrue,
                     whenFalse);
            return;
        }
        const Place variant = lowerToMemory(children[0]);
        const lil::Type tagType = lil::Type::integer(module.typeLayouts.variantTagBits(type));
        const lil::Value tag = builder.load(tagType, variant.address);
        Join hit = makeJoin();
        branchTo(
            builder.compare(lil::IntPredicate::Equal, tag,
                            function.intConstant(tagType, static_cast<std::int64_t>(position))),
            hit, whenFalse);
        bind(hit);
        bindParts(type, position, variant, children.subspan(1));
        jumpTo(whenTrue);
        return;
    }
    default:
        branchTo(lowerScalar(node), whenTrue, whenFalse);
        return;
    }
}

// Runs what `defer` put off since the mark, and keeps it for other ways out.
void FunctionLowering::runDefers(std::size_t mark)
{
    if (defers.size() <= mark)
    {
        return;
    }
    const std::vector<Node> all = defers;
    while (defers.size() > mark && isReachable)
    {
        const Node content = defers.back();
        defers.pop_back();
        lowerScope(content);
    }
    defers = all;
}

} // namespace blitz::hil
