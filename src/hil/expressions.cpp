#include "blitz/hil/nodeBuilder.hpp"
#include "hil/signs.hpp"

#include <algorithm>
#include <format>
#include <numeric>
#include <utility>

// Operations on values and places.
namespace blitz::hil
{

namespace
{

bool isShift(BinaryOperator operation)
{
    return operation == BinaryOperator::ShiftLeft || operation == BinaryOperator::ShiftRight;
}

bool isBitwise(BinaryOperator operation)
{
    return operation == BinaryOperator::And || operation == BinaryOperator::Or ||
           operation == BinaryOperator::Xor;
}

// The type that the operation works on: the elements of a vector, or the type itself.
Type scalarOf(const TypeTable& types, Type type)
{
    return types.kind(type) == TypeKind::Vector ? types.element(type) : type;
}

} // namespace

std::uint32_t NodeBuilder::bitsOf(Type type) const
{
    return types.kind(type) == TypeKind::PointerInt ? module.layout.pointerBits()
                                                    : types.intBits(type);
}

bool NodeBuilder::hasPlace(Node node) const
{
    switch (kindOf(node))
    {
    case NodeKind::Variable:
    case NodeKind::Global:
    case NodeKind::Deref:
        return true;
    case NodeKind::Member:
        return hasPlace(body.child(node, 0));
    case NodeKind::Element:
    {
        const TypeKind base = typeKind(body.child(node, 0));
        return base == TypeKind::Slice || base == TypeKind::Pointer ||
               hasPlace(body.child(node, 0));
    }
    case NodeKind::Rule:
        return data(node).detailAs<RuleKind>() == RuleKind::Unchecked &&
               hasPlace(body.child(node, 0));
    default:
        return false;
    }
}

bool NodeBuilder::isWritable(Node place) const
{
    switch (kindOf(place))
    {
    case NodeKind::Variable:
        return !body.data(body.local(place)).isConst;
    case NodeKind::Global:
        return !module.global(body.symbol(place))->isConst;
    case NodeKind::Deref:
        return !types.pointerOptions(typeOf(body.child(place, 0))).isConst;
    case NodeKind::Element:
    {
        const Node base = body.child(place, 0);
        switch (typeKind(base))
        {
        case TypeKind::Slice:
            return !types.isConstSlice(typeOf(base));
        case TypeKind::Pointer:
            return !types.pointerOptions(typeOf(base)).isConst;
        default:
            return isWritable(base);
        }
    }
    case NodeKind::Member:
    case NodeKind::Rule:
        return isWritable(body.child(place, 0));
    default:
        return false;
    }
}

std::uint64_t NodeBuilder::alignmentOf(Node place) const
{
    const auto natural = [&](Type type) -> std::uint64_t
    {
        const auto layout = module.typeLayouts.layout(type);
        return layout ? layout->alignment : 1;
    };
    const auto ofPointer = [&](Type pointer) -> std::uint64_t
    {
        const std::uint64_t alignment = types.pointerOptions(pointer).alignment;
        return alignment != 0 ? alignment : natural(types.element(pointer));
    };
    switch (kindOf(place))
    {
    case NodeKind::Deref:
        return ofPointer(typeOf(body.child(place, 0)));
    case NodeKind::Member:
    {
        const Node base = body.child(place, 0);
        const auto offsets = module.typeLayouts.partOffsets(typeOf(base));
        const std::uint64_t bits = offsets ? (*offsets)[data(place).number] : 1;
        // Zero for fields that start inside of a byte.
        return bits % 8 != 0 ? 0 : std::gcd(alignmentOf(base), bits / 8);
    }
    case NodeKind::Element:
    {
        const Node base = body.child(place, 0);
        const auto layout = module.typeLayouts.layout(typeOf(place));
        const std::uint64_t size = layout ? layout->size : 1;
        switch (typeKind(base))
        {
        case TypeKind::Slice:
            return natural(typeOf(place));
        case TypeKind::Pointer:
            return std::gcd(ofPointer(typeOf(base)), size);
        default:
            return std::gcd(alignmentOf(base), size);
        }
    }
    case NodeKind::Rule:
        return alignmentOf(body.child(place, 0));
    default:
        return natural(typeOf(place));
    }
}

bool NodeBuilder::checkStored(Type type)
{
    const TypeKind kind = types.kind(type);
    if (kind == TypeKind::Void || kind == TypeKind::Never)
    {
        error(std::format("nothing can have the type `{}` here", nameOf(type)));
        return false;
    }
    if (const auto layout = module.typeLayouts.layout(type); !layout)
    {
        error(layout.error().message);
        return false;
    }
    return true;
}

Node NodeBuilder::condition(Node node)
{
    if (isInvalid(node))
    {
        return node;
    }
    if (isUntyped(node) || (typeKind(node) != TypeKind::Bool && !isNever(node)))
    {
        return errorAt(node, isUntyped(node)
                                 ? std::string("a condition must be `bool`")
                                 : std::format("a condition must be `bool`, but this is `{}`",
                                               nameOf(typeOf(node))));
    }
    return coerce(node, types.boolType());
}

Node NodeBuilder::index(Node node)
{
    if (isInvalid(node) || isUntyped(node))
    {
        return coerce(node, types.pointerInt(Signedness::Unsigned));
    }
    if (!types.isInteger(typeOf(node)) && !isNever(node))
    {
        return errorAt(node, std::format("an index must be an integer, but this is `{}`",
                                         nameOf(typeOf(node))));
    }
    return node;
}

Node NodeBuilder::unary(UnaryOperator operation, Node operand)
{
    if (isInvalid(operand))
    {
        return operand;
    }
    if (operation == UnaryOperator::Not)
    {
        const Node value = condition(operand);
        return isInvalid(value) ? value
                                : add(NodeKind::Unary, types.boolType(), {value}, 0,
                                      static_cast<std::uint8_t>(operation));
    }
    if (isUntyped(operand))
    {
        if (kindOf(operand) == NodeKind::Integer)
        {
            const WideInt value = body.integer(operand);
            return integer(operation == UnaryOperator::Negate ? -value : ~value);
        }
        if (kindOf(operand) == NodeKind::Float && operation == UnaryOperator::Negate)
        {
            const Body::FloatLiteral literal = body.floats[data(operand).number];
            return floating(literal.value.negated(),
                            literal.text.empty() ? std::string() : "-" + literal.text);
        }
        return settle(operand);
    }
    const Type type = scalarOf(types, typeOf(operand));
    if (!types.isInteger(type) &&
        (types.kind(type) != TypeKind::Float || operation == UnaryOperator::Invert))
    {
        return errorAt(operand, std::format("`{}` does not work with `{}`",
                                            operation == UnaryOperator::Negate ? "-" : "~",
                                            nameOf(typeOf(operand))));
    }
    return add(NodeKind::Unary, typeOf(operand), {operand}, 0,
               static_cast<std::uint8_t>(operation));
}

Node NodeBuilder::binary(BinaryOperator operation, Node left, Node right)
{
    using enum BinaryOperator;
    if (anyInvalid({left, right}))
    {
        return isInvalid(left) ? left : right;
    }
    if (isUntyped(left) && isUntyped(right))
    {
        return foldLiterals(operation, left, right);
    }
    const auto detail = static_cast<std::uint8_t>(operation);
    if (!isUntyped(left) && typeKind(left) == TypeKind::Pointer &&
        (operation == Add || operation == Subtract))
    {
        if (types.pointerOptions(typeOf(left)).isNullable)
        {
            return errorAt(left, "this pointer may be null");
        }
        right =
            isUntyped(right) ? coerce(right, types.pointerInt(Signedness::Signed)) : index(right);
        if (isInvalid(right) || !checkStored(types.element(typeOf(left))))
        {
            return add(NodeKind::Invalid, {});
        }
        // The result may be less aligned than the pointer.
        PointerOptions options = types.pointerOptions(typeOf(left));
        const Type target = types.element(typeOf(left));
        if (options.alignment != 0)
        {
            const auto layout = *module.typeLayouts.layout(target);
            options.alignment =
                static_cast<std::uint32_t>(std::gcd(std::uint64_t{options.alignment}, layout.size));
            options.alignment = options.alignment >= layout.alignment ? 0 : options.alignment;
        }
        return add(NodeKind::Binary, types.pointer(target, options), {left, right}, 0, detail);
    }
    if (isShift(operation))
    {
        left = settle(left);
        if (isInvalid(left))
        {
            return left;
        }
        const Type type = typeOf(left);
        if (!types.isInteger(scalarOf(types, type)))
        {
            return errorAt(left, std::format("`{}` does not work with `{}`",
                                             signOf(OperatorSigns, operation), nameOf(type)));
        }
        if (isUntyped(right))
        {
            right = coerce(right, typeKind(left) == TypeKind::Vector
                                      ? type
                                      : types.intType(32, Signedness::Unsigned));
            const auto amount = isInvalid(right) ? std::nullopt : constantUnsigned(right);
            const std::uint32_t bits = bitsOf(scalarOf(types, type));
            if (amount && *amount >= bits)
            {
                return errorAt(right, std::format("`{}` only has {} bits", nameOf(type), bits));
            }
        }
        else if (typeOf(right) != type &&
                 (typeKind(left) == TypeKind::Vector || !types.isInteger(typeOf(right)) ||
                  types.signedness(typeOf(right)) != Signedness::Unsigned))
        {
            return errorAt(right, std::format("the amount of a shift must be `{}` or unsigned, "
                                              "but this is `{}`",
                                              nameOf(type), nameOf(typeOf(right))));
        }
        return isInvalid(right) ? right : add(NodeKind::Binary, type, {left, right}, 0, detail);
    }
    if (!unify(left, right))
    {
        return add(NodeKind::Invalid, {});
    }
    const Type type = typeOf(left);
    const Type scalar = scalarOf(types, type);
    const bool isAllowed = types.isInteger(scalar) ||
                           (types.kind(scalar) == TypeKind::Float && !isBitwise(operation)) ||
                           (types.kind(scalar) == TypeKind::Bool && isBitwise(operation));
    if (!isAllowed)
    {
        return error(std::format("`{}` does not work with `{}`", signOf(OperatorSigns, operation),
                                 nameOf(type)));
    }
    return add(NodeKind::Binary, type, {left, right}, 0, detail);
}

Node NodeBuilder::compare(Comparison comparison, Node left, Node right)
{
    if (!unify(left, right))
    {
        return add(NodeKind::Invalid, {});
    }
    const bool isEquality = comparison == Comparison::Equal || comparison == Comparison::NotEqual;
    if (isUntyped(left))
    {
        if (kindOf(left) != NodeKind::Integer || kindOf(right) != NodeKind::Integer)
        {
            return error("the type of this comparison is not clear");
        }
        const auto order = body.integer(left).compare(body.integer(right), Signedness::Signed);
        switch (comparison)
        {
        case Comparison::Equal:
            return boolean(order == 0);
        case Comparison::NotEqual:
            return boolean(order != 0);
        case Comparison::Less:
            return boolean(order < 0);
        case Comparison::LessEqual:
            return boolean(order <= 0);
        case Comparison::Greater:
            return boolean(order > 0);
        case Comparison::GreaterEqual:
            return boolean(order >= 0);
        }
    }
    const Type type = typeOf(left);
    const Type scalar = scalarOf(types, type);
    bool isAllowed = types.isInteger(scalar);
    switch (types.kind(scalar))
    {
    case TypeKind::Float:
    case TypeKind::Pointer:
    case TypeKind::Enum:
        isAllowed = true;
        break;
    case TypeKind::Bool:
    case TypeKind::ErrorSet:
    case TypeKind::Function:
        isAllowed = isEquality;
        break;
    default:
        break;
    }
    if (!isAllowed)
    {
        return error(std::format("values of the type `{}` cannot be compared{}", nameOf(type),
                                 types.kind(type) == TypeKind::Bool ? " like this" : ""));
    }
    const Type result = types.kind(type) == TypeKind::Vector
                            ? types.vector(types.count(type), types.boolType())
                            : types.boolType();
    return add(NodeKind::Compare, result, {left, right}, 0, static_cast<std::uint8_t>(comparison));
}

Node NodeBuilder::logicalAnd(Node left, Node right)
{
    left = condition(left);
    right = condition(right);
    return anyInvalid({left, right}) ? add(NodeKind::Invalid, {})
                                     : add(NodeKind::And, types.boolType(), {left, right});
}

Node NodeBuilder::logicalOr(Node left, Node right)
{
    left = condition(left);
    right = condition(right);
    return anyInvalid({left, right}) ? add(NodeKind::Invalid, {})
                                     : add(NodeKind::Or, types.boolType(), {left, right});
}

Node NodeBuilder::castLiteral(Type type, Node operand)
{
    if (types.kind(type) == TypeKind::Enum && kindOf(operand) == NodeKind::Integer)
    {
        const Node value = coerce(operand, types.element(type));
        if (isInvalid(value))
        {
            return value;
        }
        const WideInt number = body.integer(value);
        const auto items = types.enumerators(type);
        if (std::ranges::find(items, number, &Enumerator::value) == items.end())
        {
            return error(std::format("`{}` has no name for {}", nameOf(type),
                                     number.toString(types.signedness(types.element(type)))));
        }
        return add(NodeKind::Integer, type, {}, data(value).number);
    }
    if (types.kind(type) == TypeKind::Float && kindOf(operand) == NodeKind::Integer)
    {
        const FloatValue value =
            FloatValue::fromInt(types.floatKind(type), body.integer(operand), Signedness::Signed)
                .value;
        body.floats.push({.value = value, .text = {}});
        return add(NodeKind::Float, type, {}, body.floats.size() - 1);
    }
    return coerce(operand, type);
}

Node NodeBuilder::checkCast(Type type, Node operand)
{
    const Type from = typeOf(operand);
    if (converts(from, type))
    {
        return coerce(operand, type);
    }
    const TypeKind source = types.kind(from);
    const TypeKind target = types.kind(type);
    const auto isNumber = [&](Type item)
    { return types.isInteger(item) || types.kind(item) == TypeKind::Float; };
    bool isAllowed = isNumber(from) && isNumber(type);
    isAllowed |= source == TypeKind::Bool && types.isInteger(type);
    isAllowed |= source == TypeKind::Enum && types.isInteger(type);
    isAllowed |= target == TypeKind::Enum && types.isInteger(from);
    if (source == TypeKind::Pointer && target == TypeKind::Pointer)
    {
        PointerOptions options = types.pointerOptions(from);
        options.isNullable = false;
        isAllowed |= converts(types.pointer(types.element(from), options), type);
    }
    if (!isAllowed)
    {
        std::string_view hint;
        if (source == TypeKind::Pointer && target == TypeKind::Pointer)
        {
            hint = "; `@pointerCast` changes what a pointer points to";
        }
        else if (source == TypeKind::Pointer && types.isInteger(type))
        {
            hint = "; `@toAddress` gives the address";
        }
        else if (types.isInteger(from) && target == TypeKind::Bool)
        {
            hint = "; compare it with zero";
        }
        return error(std::format("`{}` cannot become `{}`{}", nameOf(from), nameOf(type), hint));
    }
    return add(NodeKind::Convert, type, {operand}, 0, static_cast<std::uint8_t>(Conversion::As));
}

Node NodeBuilder::convert(Conversion conversion, Type type, Node operand)
{
    if (isInvalid(operand))
    {
        return operand;
    }
    if (conversion == Conversion::As)
    {
        return isUntyped(operand) ? castLiteral(type, operand) : checkCast(type, operand);
    }
    operand = settle(operand);
    if (isInvalid(operand))
    {
        return operand;
    }
    const Type from = typeOf(operand);
    const TypeKind source = types.kind(from);
    const TypeKind target = types.kind(type);
    const auto totalBits = [&](Type item) -> std::uint64_t
    {
        const Type scalar = scalarOf(types, item);
        std::uint64_t bits = 0;
        if (types.isInteger(scalar))
        {
            bits = bitsOf(scalar);
        }
        else if (types.kind(scalar) == TypeKind::Float)
        {
            bits = floatFormat(types.floatKind(scalar)).bits;
        }
        return types.kind(item) == TypeKind::Vector ? bits * types.count(item) : bits;
    };
    switch (conversion)
    {
    case Conversion::Truncate:
        if (!types.isInteger(from) || !types.isInteger(type))
        {
            return error("`@truncate` works with integers");
        }
        if (totalBits(type) > totalBits(from))
        {
            return error(std::format("`{}` is not smaller than `{}`", nameOf(type), nameOf(from)));
        }
        break;
    case Conversion::Bitcast:
        if (totalBits(from) == 0 || totalBits(type) == 0)
        {
            return error("`@bitCast` works with integers, floats and vectors");
        }
        if (totalBits(from) != totalBits(type))
        {
            return error(std::format("`{}` has {} bits, but `{}` has {}", nameOf(from),
                                     totalBits(from), nameOf(type), totalBits(type)));
        }
        break;
    case Conversion::Pointer:
    {
        const bool fromPointer = source == TypeKind::Pointer || source == TypeKind::Function;
        const bool toPointer = target == TypeKind::Pointer || target == TypeKind::Function;
        if (!fromPointer || !toPointer)
        {
            return error("`@pointerCast` works with pointers");
        }
        const bool mayBeNull = source == TypeKind::Pointer && types.pointerOptions(from).isNullable;
        const bool acceptsNull =
            target == TypeKind::Pointer && types.pointerOptions(type).isNullable;
        if (mayBeNull && !acceptsNull)
        {
            return errorAt(operand, "this pointer may be null, but the new type does not allow "
                                    "that");
        }
        const auto spaceOf = [&](Type item)
        {
            return types.kind(item) == TypeKind::Pointer ? types.pointerOptions(item).addressSpace
                                                         : std::uint8_t{0};
        };
        if (spaceOf(from) != spaceOf(type))
        {
            return error("the two types are in different address spaces");
        }
        break;
    }
    case Conversion::ToAddress:
        if (source != TypeKind::Pointer && source != TypeKind::Function)
        {
            return error("`@toAddress` needs a pointer");
        }
        type = types.pointerInt(Signedness::Unsigned);
        break;
    case Conversion::FromAddress:
        if (target != TypeKind::Pointer)
        {
            return error("`@fromAddress` makes a pointer");
        }
        operand = coerce(operand, types.pointerInt(Signedness::Unsigned));
        if (isInvalid(operand))
        {
            return operand;
        }
        break;
    default:
        std::unreachable();
    }
    return add(NodeKind::Convert, type, {operand}, 0, static_cast<std::uint8_t>(conversion));
}

void NodeBuilder::markAddressTaken(Node place)
{
    switch (kindOf(place))
    {
    case NodeKind::Variable:
        body.locals[data(place).number].isAddressTaken = true;
        break;
    case NodeKind::Element:
        if (typeKind(body.child(place, 0)) == TypeKind::Slice ||
            typeKind(body.child(place, 0)) == TypeKind::Pointer)
        {
            break;
        }
        [[fallthrough]];
    case NodeKind::Member:
    case NodeKind::Rule:
        markAddressTaken(body.child(place, 0));
        break;
    default:
        break;
    }
}

Node NodeBuilder::addressOf(Node place)
{
    if (isInvalid(place) || kindOf(place) == NodeKind::Function)
    {
        return place;
    }
    if (isUntyped(place) || !hasPlace(place))
    {
        return errorAt(place, "only variables and memory have an address");
    }
    const Node base = kindOf(place) == NodeKind::Element ? body.child(place, 0) : Node();
    if (base.isValid() && typeKind(base) == TypeKind::Vector)
    {
        return errorAt(place, "an element of a vector has no address");
    }
    const Type type = typeOf(place);
    const std::uint64_t alignment = alignmentOf(place);
    const std::uint64_t natural = module.typeLayouts.layout(type)->alignment;
    if (alignment == 0)
    {
        return errorAt(place, "this field does not start at a full byte");
    }
    markAddressTaken(place);
    const PointerOptions options = {
        .isConst = !isWritable(place),
        .alignment = static_cast<std::uint32_t>(alignment < natural ? alignment : 0)};
    return add(NodeKind::AddressOf, types.pointer(type, options), {place});
}

Node NodeBuilder::dereference(Node pointer)
{
    if (isInvalid(pointer) || isUntyped(pointer) || typeKind(pointer) != TypeKind::Pointer)
    {
        return isInvalid(pointer) ? pointer : errorAt(pointer, "`.*` needs a pointer");
    }
    if (types.pointerOptions(typeOf(pointer)).isNullable)
    {
        return errorAt(pointer, std::format("this pointer may be null; check it with `is {} name`",
                                            nameOf(notNullType(pointer))));
    }
    const Type target = types.element(typeOf(pointer));
    return checkStored(target) ? add(NodeKind::Deref, target, {pointer})
                               : add(NodeKind::Invalid, {});
}

Node NodeBuilder::reach(Node base)
{
    base = settle(base);
    if (isInvalid(base) || typeKind(base) != TypeKind::Pointer)
    {
        return base;
    }
    switch (types.kind(types.element(typeOf(base))))
    {
    case TypeKind::Struct:
    case TypeKind::Union:
    case TypeKind::Tuple:
    case TypeKind::Slice:
    case TypeKind::Array:
        return dereference(base);
    default:
        return base;
    }
}

Node NodeBuilder::memberAt(Node base, std::uint64_t position, Type type)
{
    return add(NodeKind::Member, type, {base}, position);
}

Node NodeBuilder::member(Node base, Name name)
{
    base = reach(base);
    if (isInvalid(base))
    {
        return base;
    }
    const Type type = typeOf(base);
    const std::string_view wanted = module.text(name);
    switch (types.kind(type))
    {
    case TypeKind::Struct:
    case TypeKind::Union:
    {
        const auto fields = types.fields(type);
        const auto found = std::ranges::find(fields, name, &Field::name);
        if (found != fields.end())
        {
            return memberAt(base, static_cast<std::uint64_t>(found - fields.begin()), found->type);
        }
        break;
    }
    case TypeKind::Slice:
        if (wanted == "ptr")
        {
            // Null for an empty slice without memory, but nothing can be read through that.
            return memberAt(
                base, 0, types.pointer(types.element(type), {.isConst = types.isConstSlice(type)}));
        }
        if (wanted == "len")
        {
            return memberAt(base, 1, types.pointerInt(Signedness::Unsigned));
        }
        break;
    case TypeKind::Array:
        if (wanted == "len")
        {
            return coerce(integer(WideInt(64, types.count(type)).extend(65, Signedness::Unsigned)),
                          types.pointerInt(Signedness::Unsigned));
        }
        break;
    default:
        break;
    }
    return error(std::format("`{}` has no member `{}`", nameOf(type), wanted));
}

Node NodeBuilder::member(Node base, std::uint64_t position)
{
    base = reach(base);
    if (isInvalid(base))
    {
        return base;
    }
    if (typeKind(base) != TypeKind::Tuple || position >= types.members(typeOf(base)).size())
    {
        return error(std::format("`{}` has no member `{}`", nameOf(typeOf(base)), position));
    }
    return memberAt(base, position, types.members(typeOf(base))[position]);
}

Node NodeBuilder::element(Node base, Node position)
{
    base = reach(base);
    position = index(position);
    if (anyInvalid({base, position}))
    {
        return isInvalid(base) ? base : position;
    }
    const Type type = typeOf(base);
    switch (types.kind(type))
    {
    case TypeKind::Array:
    case TypeKind::Vector:
        if (const auto known = constantInteger(position); known && !types.isScalable(type))
        {
            const bool isUnsigned = types.signedness(typeOf(position)) == Signedness::Unsigned;
            const auto value = known->toUnsigned();
            if ((!isUnsigned && known->isNegative()) || !value || *value >= types.count(type))
            {
                return errorAt(position,
                               std::format("`{}` has no element {}", nameOf(type),
                                           known->toString(types.signedness(typeOf(position)))));
            }
        }
        break;
    case TypeKind::Slice:
        break;
    case TypeKind::Pointer:
        if (types.pointerOptions(type).isNullable)
        {
            return errorAt(base, "this pointer may be null");
        }
        if (!checkStored(types.element(type)))
        {
            return add(NodeKind::Invalid, {});
        }
        break;
    default:
        return errorAt(base, std::format("`{}` has no elements", nameOf(type)));
    }
    return add(NodeKind::Element, types.element(type), {base, position});
}

Node NodeBuilder::slice(Node base, Node start, Node end)
{
    base = settle(base);
    if (start.isValid())
    {
        start = index(start);
    }
    if (end.isValid())
    {
        end = index(end);
    }
    if (isInvalid(base) || (start.isValid() && isInvalid(start)) ||
        (end.isValid() && isInvalid(end)))
    {
        return add(NodeKind::Invalid, {});
    }
    if (typeKind(base) == TypeKind::Array)
    {
        base = addressOf(base);
        if (isInvalid(base))
        {
            return base;
        }
    }
    const Type type = typeOf(base);
    Type element = {};
    bool isConst = false;
    if (types.kind(type) == TypeKind::Slice)
    {
        element = types.element(type);
        isConst = types.isConstSlice(type);
    }
    else if (types.kind(type) == TypeKind::Pointer)
    {
        const PointerOptions options = types.pointerOptions(type);
        element = types.element(type);
        isConst = options.isConst;
        if (options.isNullable)
        {
            return errorAt(base, "this pointer may be null");
        }
        if (options.alignment != 0 || options.addressSpace != 0)
        {
            return errorAt(base, "a slice needs an ordinary pointer");
        }
        if (types.kind(element) == TypeKind::Array)
        {
            element = types.element(element);
        }
        else if (!end.isValid())
        {
            return error("this slice needs an end, because a pointer has no length");
        }
        if (!checkStored(element))
        {
            return add(NodeKind::Invalid, {});
        }
    }
    else
    {
        return errorAt(base, std::format("`{}` cannot be sliced", nameOf(type)));
    }
    return add(NodeKind::SliceOf, types.slice(element, isConst),
               {base, emptyIfInvalid(start), emptyIfInvalid(end)});
}

Node NodeBuilder::call(Node function, std::span<const Node> arguments)
{
    for (const Node argument : arguments)
    {
        if (isInvalid(argument))
        {
            return argument;
        }
    }
    function = settle(function);
    if (isInvalid(function))
    {
        return function;
    }
    const Type type = typeOf(function);
    if (types.kind(type) != TypeKind::Function)
    {
        return errorAt(function, std::format("`{}` cannot be called", nameOf(type)));
    }
    const auto parameters = types.members(type);
    const bool isVariadic = types.isVariadic(type);
    if (arguments.size() < parameters.size() ||
        (arguments.size() > parameters.size() && !isVariadic))
    {
        const std::string target = kindOf(function) == NodeKind::Function
                                       ? std::format("`{}`", module.name(body.symbol(function)))
                                       : std::string("this function");
        return error(std::format("{} takes {}{} argument{}, not {}", target,
                                 isVariadic ? "at least " : "", parameters.size(),
                                 parameters.size() == 1 ? "" : "s", arguments.size()));
    }
    SmallVector<Node, 8> children;
    children.push(function);
    for (std::size_t position = 0; position < arguments.size(); ++position)
    {
        Node value = arguments[position];
        if (position < parameters.size())
        {
            value = coerce(value, parameters[position]);
        }
        else
        {
            // C passes small values to variadic functions as `int` and `double`.
            value = settle(value);
            if (!isInvalid(value))
            {
                const Type given = typeOf(value);
                const TypeKind kind = types.kind(given);
                const bool isSmall =
                    kind == TypeKind::Bool || (kind == TypeKind::Int && types.intBits(given) < 32);
                if (isSmall)
                {
                    value = addAt(value, NodeKind::Convert, types.intType(32, Signedness::Signed),
                                  {value}, 0, static_cast<std::uint8_t>(Conversion::As));
                }
                else if (kind == TypeKind::Float && types.floatKind(given) == FloatKind::F32)
                {
                    value = addAt(value, NodeKind::Convert, types.floatType(FloatKind::F64),
                                  {value}, 0, static_cast<std::uint8_t>(Conversion::As));
                }
            }
        }
        if (isInvalid(value))
        {
            return value;
        }
        children.push(value);
    }
    return addList(NodeKind::Call, types.element(type), children);
}

std::optional<Type> NodeBuilder::commonType(std::span<const Node> alternatives)
{
    // Prefers the type that the others convert to.
    Type result = {};
    Node first = {};
    for (const Node item : alternatives)
    {
        if (isInvalid(item))
        {
            return std::nullopt;
        }
        if (isUntyped(item) || isNever(item))
        {
            continue;
        }
        const Type type = typeOf(item);
        if (!result.isValid() || converts(result, type))
        {
            result = type;
            first = item;
        }
        else if (!converts(type, result))
        {
            errorAt(item, std::format("this is `{}`, but the other choice is `{}`", nameOf(type),
                                      nameOf(result)));
            return std::nullopt;
        }
    }
    if (!result.isValid() &&
        std::ranges::all_of(alternatives, [&](Node item) { return isNever(item); }))
    {
        return types.neverType();
    }
    return result;
}

Node NodeBuilder::select(Node chosen, Node whenTrue, Node whenFalse)
{
    chosen = condition(chosen);
    const Node choices[] = {whenTrue, whenFalse};
    const std::optional<Type> type = commonType(choices);
    if (!type || isInvalid(chosen))
    {
        return add(NodeKind::Invalid, {});
    }
    if (!type->isValid())
    {
        return add(NodeKind::Select, {}, {chosen, whenTrue, whenFalse});
    }
    whenTrue = coerce(whenTrue, *type);
    whenFalse = coerce(whenFalse, *type);
    return anyInvalid({whenTrue, whenFalse})
               ? add(NodeKind::Invalid, {})
               : add(NodeKind::Select, *type, {chosen, whenTrue, whenFalse});
}

Type NodeBuilder::notNullType(Node pointer)
{
    if (isInvalid(pointer))
    {
        return {};
    }
    if (isUntyped(pointer) || typeKind(pointer) != TypeKind::Pointer)
    {
        errorAt(pointer, "expected a pointer");
        return {};
    }
    PointerOptions options = types.pointerOptions(typeOf(pointer));
    if (!options.isNullable)
    {
        errorAt(pointer, "this pointer is never null");
        return {};
    }
    options.isNullable = false;
    return types.pointer(types.element(typeOf(pointer)), options);
}

Node NodeBuilder::isNotNull(Node pointer, Local value)
{
    const Type type = notNullType(pointer);
    if (!type.isValid())
    {
        return add(NodeKind::Invalid, {});
    }
    if (!converts(type, body.data(value).type))
    {
        return error(std::format("the pointer is `{}`, not `{}`", nameOf(type),
                                 nameOf(body.data(value).type)));
    }
    return add(NodeKind::Is, types.boolType(), {pointer, local(value)}, NotNull);
}

Node NodeBuilder::isCase(Node variant, Name name, std::span<const Local> parts)
{
    variant = settle(variant);
    if (isInvalid(variant))
    {
        return variant;
    }
    if (typeKind(variant) != TypeKind::Variant)
    {
        return errorAt(variant, std::format("`{}` is not a variant", nameOf(typeOf(variant))));
    }
    const auto position = findCase(typeOf(variant), name);
    if (!position)
    {
        return add(NodeKind::Invalid, {});
    }
    const auto expected = partTypes(typeOf(variant), *position);
    SmallVector<Node, 4> children;
    children.push(variant);
    for (const Local part : parts)
    {
        children.push(local(part));
    }
    check(expected.size() == parts.size(), "wrong number of parts");
    return addList(NodeKind::Is, types.boolType(), children, *position);
}

bool NodeBuilder::isErrorResult(Node node)
{
    if (isInvalid(node))
    {
        return false;
    }
    if (isUntyped(node) || typeKind(node) != TypeKind::ErrorResult)
    {
        errorAt(node, isUntyped(node) ? std::string("expected an error result")
                                      : std::format("expected an error result, but this is `{}`",
                                                    nameOf(typeOf(node))));
        return false;
    }
    return true;
}

Node NodeBuilder::tryValue(Node result)
{
    if (!isErrorResult(result))
    {
        return add(NodeKind::Invalid, {});
    }
    const Type type = typeOf(result);
    if (!resultType.isValid() || types.kind(resultType) != TypeKind::ErrorResult ||
        types.errorSet(resultType) != types.errorSet(type))
    {
        return error(std::format("`try` returns errors of `{}`, which this function cannot return",
                                 nameOf(types.errorSet(type))));
    }
    return add(NodeKind::Try, types.element(type), {result});
}

Node NodeBuilder::catchError(Node result, Node handler, std::optional<Local> caught)
{
    if (isInvalid(handler) || !isErrorResult(result))
    {
        return add(NodeKind::Invalid, {});
    }
    const Type type = types.element(typeOf(result));
    if (types.kind(type) == TypeKind::Void && !isUntyped(handler) &&
        typeKind(handler) != TypeKind::Void && !isNever(handler))
    {
        return errorAt(handler, "there is no value here that could be replaced");
    }
    handler = coerce(handler, type);
    if (isInvalid(handler))
    {
        return handler;
    }
    return caught ? add(NodeKind::Catch, type, {result, handler, local(*caught)})
                  : add(NodeKind::Catch, type, {result, handler});
}

Node NodeBuilder::rule(RuleKind kind, Node operand)
{
    if (isInvalid(operand))
    {
        return operand;
    }
    if (kind != RuleKind::Overflowing)
    {
        // Literals are exact whatever the rule is.
        return isUntyped(operand) ? operand
                                  : add(NodeKind::Rule, typeOf(operand), {operand}, 0,
                                        static_cast<std::uint8_t>(kind));
    }
    operand = settle(operand);
    if (isInvalid(operand))
    {
        return operand;
    }
    if (!types.isInteger(typeOf(operand)))
    {
        return errorAt(operand, "`@overflowing` works with integers");
    }
    const Type members[] = {typeOf(operand), types.boolType()};
    return add(NodeKind::Rule, types.tuple(members), {operand}, 0, static_cast<std::uint8_t>(kind));
}

std::optional<WideInt> NodeBuilder::constantInteger(Node node) const
{
    return constantInteger(body, node);
}

std::optional<WideInt> NodeBuilder::constantInteger(const Body& owner, Node node) const
{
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
                   ? constantInteger(global.body, global.body.root)
                   : std::nullopt;
    }
    case NodeKind::Convert:
    {
        const auto value = constantInteger(owner, owner.child(node, 0));
        const Type from = owner.type(owner.child(node, 0));
        if (!value || !types.isInteger(type) || !types.isInteger(from))
        {
            return std::nullopt;
        }
        const std::uint32_t bits = bitsOf(type);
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
        const auto left = constantInteger(owner, owner.child(node, 0));
        const auto right = constantInteger(owner, owner.child(node, 1));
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

std::optional<std::uint64_t> NodeBuilder::constantUnsigned(Node node) const
{
    const auto value = constantInteger(node);
    if (!value || (!typeOf(node).isValid() && value->isNegative()))
    {
        return std::nullopt;
    }
    return value->toUnsigned();
}

} // namespace blitz::hil
