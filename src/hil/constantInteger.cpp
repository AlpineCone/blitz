#include "hil/constantInteger.hpp"

namespace blitz::hil
{

std::uint32_t integerBits(const Module& module, Type type)
{
    return module.types.kind(type) == TypeKind::PointerInt ? module.layout.pointerBits()
                                                           : module.types.intBits(type);
}

namespace
{

// `steps` limits the work, because constants can depend on each other in a circle.
std::optional<WideInt> evaluate(const Module& module, const Body& owner, Node node,
                                std::uint32_t& steps)
{
    if (steps == 0)
    {
        return std::nullopt;
    }
    --steps;
    const TypeTable& types = module.types;
    const Type type = owner.type(node);
    switch (owner.kind(node))
    {
    case NodeKind::Integer:
        return owner.integer(node);
    case NodeKind::Bool:
        return WideInt(1, owner.data(node).number);
    case NodeKind::Global:
    {
        const Global& global = *module.global(owner.symbol(node));
        return global.isConst && global.body.root.isValid()
                   ? evaluate(module, global.body, global.body.root, steps)
                   : std::nullopt;
    }
    case NodeKind::Convert:
    {
        const auto value = evaluate(module, owner, owner.child(node, 0), steps);
        const Type from = owner.type(owner.child(node, 0));
        if (!value || !types.isInteger(type) || !types.isInteger(from))
        {
            return std::nullopt;
        }
        const std::uint32_t bits = integerBits(module, type);
        const bool isKept =
            owner.data(node).detailAs<Conversion>() != Conversion::As ||
            (types.signedness(type) == Signedness::Unsigned
                 ? value->activeBits() <= bits &&
                       (types.signedness(from) == Signedness::Unsigned || !value->isNegative())
                 : (types.signedness(from) == Signedness::Signed
                        ? value->signedBits()
                        : value->activeBits() + 1) <= bits);
        return isKept ? std::optional(value->resize(bits, types.signedness(from))) : std::nullopt;
    }
    case NodeKind::Binary:
    {
        const auto left = evaluate(module, owner, owner.child(node, 0), steps);
        const auto right = evaluate(module, owner, owner.child(node, 1), steps);
        if (!left || !right || left->width() != right->width() || !types.isInteger(type))
        {
            return std::nullopt;
        }
        const Signedness signedness = types.signedness(type);
        switch (owner.data(node).detailAs<BinaryOperator>())
        {
        case BinaryOperator::Add:
            return *left + *right;
        case BinaryOperator::Subtract:
            return *left - *right;
        case BinaryOperator::Multiply:
            return *left * *right;
        case BinaryOperator::Divide:
            return right->isZero() ? std::nullopt
                                   : std::optional(left->divide(*right, signedness).quotient);
        case BinaryOperator::Remainder:
            return right->isZero() ? std::nullopt
                                   : std::optional(left->divide(*right, signedness).remainder);
        case BinaryOperator::And:
            return *left & *right;
        case BinaryOperator::Or:
            return *left | *right;
        case BinaryOperator::Xor:
            return *left ^ *right;
        default:
            return std::nullopt;
        }
    }
    default:
        return std::nullopt;
    }
}

} // namespace

std::optional<WideInt> constantInteger(const Module& module, const Body& owner, Node node)
{
    std::uint32_t steps = 1000;
    return evaluate(module, owner, node, steps);
}

} // namespace blitz::hil
