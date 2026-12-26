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

std::optional<WideInt> convert(const Module& module, Conversion conversion, Type from, Type to,
                               const WideInt& value)
{
    const TypeTable& types = module.types;
    if (!types.isInteger(to) || !types.isInteger(from))
    {
        return std::nullopt;
    }
    const std::uint32_t bits = integerBits(module, to);
    const bool isKept =
        conversion != Conversion::As ||
        (types.signedness(to) == Signedness::Unsigned
             ? value.activeBits() <= bits &&
                   (types.signedness(from) == Signedness::Unsigned || !value.isNegative())
             : (types.signedness(from) == Signedness::Signed ? value.signedBits()
                                                             : value.activeBits() + 1) <= bits);
    return isKept ? std::optional(value.resize(bits, types.signedness(from))) : std::nullopt;
}

std::optional<WideInt> calculate(BinaryOperator operation, Signedness signedness,
                                 const WideInt& left, const WideInt& right)
{
    if (left.width() != right.width())
    {
        return std::nullopt;
    }
    switch (operation)
    {
    case BinaryOperator::Add:
        return left + right;
    case BinaryOperator::Subtract:
        return left - right;
    case BinaryOperator::Multiply:
        return left * right;
    case BinaryOperator::Divide:
        return right.isZero() ? std::nullopt
                              : std::optional(left.divide(right, signedness).quotient);
    case BinaryOperator::Remainder:
        return right.isZero() ? std::nullopt
                              : std::optional(left.divide(right, signedness).remainder);
    case BinaryOperator::And:
        return left & right;
    case BinaryOperator::Or:
        return left | right;
    case BinaryOperator::Xor:
        return left ^ right;
    default:
        return std::nullopt;
    }
}

struct Part
{
    const Body* owner;
    Node node;
};

// Lists the parts of a calculation, each one before its operands. This doesn't use recursion,
// because a constant can be the start of a long chain of other constants.
bool collectParts(const Module& module, SmallVector<Part, 8>& parts)
{
    // Constants can depend on each other in a circle.
    constexpr std::size_t limit = 10000;
    SmallVector<Part, 8> open;
    open.push(parts[0]);
    parts.clear();
    while (!open.empty())
    {
        const Part part = open.back();
        open.truncate(open.size() - 1);
        parts.push(part);
        if (parts.size() > limit)
        {
            return false;
        }
        switch (part.owner->kind(part.node))
        {
        case NodeKind::Integer:
        case NodeKind::Bool:
            break;
        case NodeKind::Global:
        {
            const Global& global = *module.global(part.owner->symbol(part.node));
            if (!global.isConst || !global.body.root.isValid())
            {
                return false;
            }
            open.push({&global.body, global.body.root});
            break;
        }
        case NodeKind::Convert:
        case NodeKind::Binary:
            for (const Node child : part.owner->children(part.node))
            {
                open.push({part.owner, child});
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

} // namespace

std::optional<WideInt> constantInteger(const Module& module, const Body& owner, Node node)
{
    SmallVector<Part, 8> parts;
    parts.push({&owner, node});
    if (!collectParts(module, parts))
    {
        return std::nullopt;
    }
    SmallVector<WideInt, 4> values;
    for (std::size_t index = parts.size(); index != 0; --index)
    {
        const Body& body = *parts[index - 1].owner;
        const Node part = parts[index - 1].node;
        const Type type = body.type(part);
        std::optional<WideInt> value;
        switch (body.kind(part))
        {
        case NodeKind::Integer:
            value = body.integer(part);
            break;
        case NodeKind::Bool:
            value = WideInt(1, body.data(part).number);
            break;
        case NodeKind::Global:
            continue;
        case NodeKind::Convert:
            value = convert(module, body.data(part).detailAs<Conversion>(),
                            body.type(body.child(part, 0)), type, values.back());
            values.truncate(values.size() - 1);
            break;
        default:
        {
            const WideInt right = values.back();
            values.truncate(values.size() - 1);
            if (module.types.isInteger(type))
            {
                value = calculate(body.data(part).detailAs<BinaryOperator>(),
                                  module.types.signedness(type), values.back(), right);
            }
            values.truncate(values.size() - 1);
            break;
        }
        }
        if (!value)
        {
            return std::nullopt;
        }
        values.push(*value);
    }
    return values.back();
}

} // namespace blitz::hil
