#pragma once

#include "hil/functionLowering.hpp"

#include <vector>

namespace blitz::hil
{

template <typename LowerArm>
void FunctionLowering::lowerMatch(Node node, const LowerArm& lowerArm)
{
    const auto children = body.children(node);
    const Type variant = typeOf(children[0]);
    const Place from = lowerToMemory(children[0]);
    if (!isReachable)
    {
        return;
    }
    const std::size_t count = children.size() - 1;
    Join end = makeJoin();
    Join missing = makeJoin();
    std::vector<Join> cases(count, makeJoin());
    const lil::Type tagType = lil::Type::integer(module.typeLayouts.variantTagBits(variant));
    const lil::Value tag = builder.load(tagType, from.address);
    const std::uint32_t exit = addExit(tag, 1);
    exits[exit].isSwitch = true;
    bool hasElse = false;
    for (std::size_t index = 0; index < count; ++index)
    {
        const std::uint64_t position = body.data(children[index + 1]).number;
        if (position == ElseCase)
        {
            hasElse = true;
            addEdge(cases[index], exit, 0);
            continue;
        }
        Exit& selector = exits[exit];
        selector.targets.emplace().caseValue =
            function.intConstant(tagType, static_cast<std::int64_t>(position));
        ++selector.openTargets;
        addEdge(cases[index], exit, selector.targets.size() - 1);
    }
    if (!hasElse)
    {
        addEdge(missing, exit, 0);
    }
    setUnreachable();
    for (std::size_t index = 0; index < count; ++index)
    {
        const Node item = children[index + 1];
        const auto parts = body.children(item);
        bind(cases[index]);
        if (body.data(item).number != ElseCase)
        {
            bindParts(variant, body.data(item).number, from, parts.first(parts.size() - 1));
        }
        if (isReachable)
        {
            lowerArm(parts.back());
        }
        jumpTo(end);
    }
    bind(missing);
    if (isReachable)
    {
        builder.trap(lil::TrapReason::Conversion);
        setUnreachable();
    }
    bind(end);
}

template <typename Store>
void FunctionLowering::lowerChoices(Node node, const Store& store)
{
    if (body.kind(node) == NodeKind::Match)
    {
        lowerMatch(node, store);
        return;
    }
    const auto children = body.children(node);
    Join whenTrue = makeJoin();
    Join whenFalse = makeJoin();
    Join end = makeJoin();
    lowerCondition(children[0], whenTrue, whenFalse);
    bind(whenTrue);
    if (isReachable)
    {
        store(children[1]);
    }
    jumpTo(end);
    bind(whenFalse);
    if (isReachable)
    {
        store(children[2]);
    }
    jumpTo(end);
    bind(end);
}

} // namespace blitz::hil
