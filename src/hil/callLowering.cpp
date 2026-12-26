#include "hil/functionLowering.hpp"

#include <utility>

namespace blitz::hil
{

void FunctionLowering::passPieces(const Place& from, const PassPlan& plan,
                                  SmallVector<lil::Value, 8>& arguments)
{
    for (const Leaf& piece : plan.pieces)
    {
        // The struct may have padding, which has no value.
        arguments.push(builder.load(piece.type, moveAddress(from.address, piece.offset), 8,
                                    lil::Flag::Frozen));
    }
}

void FunctionLowering::passArgument(Node node, const PassPlan& plan,
                                    SmallVector<lil::Value, 8>& arguments)
{
    const Type type = typeOf(node);
    switch (plan.mode)
    {
    case PassMode::Leaves:
        arguments.append(lowerValue(node));
        break;
    case PassMode::Pointer:
    {
        // The function may change its copy.
        const Place place = temporary(type);
        lowerInto(node, place);
        arguments.push(place.address);
        break;
    }
    case PassMode::Pieces:
    {
        const Place place = temporary(type, 16);
        lowerInto(node, place);
        if (isReachable)
        {
            passPieces(place, plan, arguments);
        }
        break;
    }
    }
}

Leaves FunctionLowering::lowerCall(Node node, const Place* target)
{
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    const Node callee = children[0];
    const Type type = typeOf(callee);
    const bool isDirect = body.kind(callee) == NodeKind::Function;
    const std::size_t known = types.members(type).size();
    SmallVector<Type, 4> extras;
    for (std::size_t index = known + 1; index < children.size(); ++index)
    {
        extras.push(typeOf(children[index]));
    }
    const bool isC = !isDirect || owner.usesC(body.symbol(callee));
    const CallInterface plan = makeInterface(module, owner.shapes, type, isC, extras);
    if (plan.problem)
    {
        owner.unsupported(item.location, *plan.problem);
    }

    const Rules outer = std::exchange(rules, {});
    const lil::Value address = isDirect ? lil::Value() : lowerScalar(callee);
    const Shape& shape = shapeOf(item.type);
    SmallVector<lil::Value, 8> arguments;
    Place memory;
    if (plan.result.mode == PassMode::Pointer)
    {
        memory = target != nullptr ? *target : temporary(item.type);
        arguments.push(memory.address);
    }
    for (std::size_t index = 1; index < children.size(); ++index)
    {
        passArgument(children[index], plan.parameters[index - 1], arguments);
    }
    rules = outer;
    if (!isReachable)
    {
        return poison(item.type);
    }
    builder.setLocation(item.location);
    const std::span<const lil::Value> passed(arguments.data(), arguments.size());
    const lil::ValueRange results = isDirect
                                        ? builder.call(owner.symbolOf(body.symbol(callee)), passed)
                                        : builder.callIndirect(address, plan.signature, passed);
    if (types.kind(item.type) == TypeKind::Never)
    {
        builder.unreachable();
        setUnreachable();
        return {};
    }
    switch (plan.result.mode)
    {
    case PassMode::Leaves:
    {
        Leaves leaves;
        for (const lil::Value value : results)
        {
            leaves.push(value);
        }
        return leaves;
    }
    case PassMode::Pointer:
        return shape.isMemory ? Leaves() : loadPlace(memory, item.type);
    case PassMode::Pieces:
    {
        // The last piece may be larger than the rest of the struct.
        const Place pieces = temporary(item.type, 16);
        for (std::size_t index = 0; index < results.size(); ++index)
        {
            builder.store(results[index],
                          moveAddress(pieces.address, plan.result.pieces[index].offset), 8);
        }
        if (!shape.isMemory)
        {
            return loadPlace(pieces, item.type);
        }
        if (target != nullptr)
        {
            copy(*target, pieces, item.type, false);
        }
        return {};
    }
    }
    std::unreachable();
}

} // namespace blitz::hil
