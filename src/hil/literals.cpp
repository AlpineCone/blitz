#include "blitz/hil/nodeBuilder.hpp"
#include "types/names.hpp"

#include <algorithm>
#include <format>

// Literals, and the conversions that happen on their own.
namespace blitz::hil
{

namespace
{

// Wide enough for every literal that people write.
constexpr std::uint32_t LiteralBits = 1024;

} // namespace

bool NodeBuilder::isUntyped(Node node) const
{
    return !typeOf(node).isValid() && !isInvalid(node);
}

// Whether the value without a type can become a number, such as `isLarge ? 100 : 1`.
bool NodeBuilder::isOpenNumber(Node node) const
{
    switch (kindOf(node))
    {
    case NodeKind::Integer:
    case NodeKind::Float:
    case NodeKind::Select:
    case NodeKind::Match:
    case NodeKind::Unary:
    case NodeKind::Binary:
        return true;
    default:
        return false;
    }
}

bool NodeBuilder::isNever(Node node) const
{
    return typeOf(node).isValid() && typeKind(node) == TypeKind::Never;
}

bool NodeBuilder::anyInvalid(std::initializer_list<Node> nodes) const
{
    return std::ranges::any_of(nodes, [&](Node node) { return isInvalid(node); });
}

Node NodeBuilder::addList(NodeKind kind, Type type, std::span<const Node> children,
                          std::uint64_t number, std::uint8_t detail)
{
    body.isBroken |= kind == NodeKind::Invalid;
    std::uint16_t depth = 0;
    for (const Node child : children)
    {
        depth = std::max(depth, body.data(child).depth);
    }
    depth = depth == std::numeric_limits<std::uint16_t>::max() ? depth : depth + 1;
    const Node node(body.nodes.size());
    body.nodes.push({.kind = kind,
                     .detail = detail,
                     .depth = depth,
                     .type = type,
                     .firstChild = static_cast<std::uint32_t>(body.pool.size()),
                     .childCount = static_cast<std::uint32_t>(children.size()),
                     .number = number,
                     .location = location});
    body.pool.append(children);
    return node;
}

Node NodeBuilder::add(NodeKind kind, Type type, std::initializer_list<Node> children,
                      std::uint64_t number, std::uint8_t detail)
{
    return addList(kind, type, {children.begin(), children.size()}, number, detail);
}

Node NodeBuilder::addAt(Node place, NodeKind kind, Type type, std::initializer_list<Node> children,
                        std::uint64_t number, std::uint8_t detail)
{
    const SourceLocation outer = location;
    location = body.location(place);
    const Node node = add(kind, type, children, number, detail);
    location = outer;
    return node;
}

Node NodeBuilder::error(std::string message)
{
    const bool needsContext = !location.isValid() && !context.empty();
    diagnostics.error(location, needsContext ? context + ": " + message : std::move(message));
    return add(NodeKind::Invalid, {});
}

Node NodeBuilder::errorAt(Node place, std::string message)
{
    const SourceLocation outer = location;
    location = body.location(place);
    const Node result = error(std::move(message));
    location = outer;
    return result;
}

Node NodeBuilder::emptyIfInvalid(Node node)
{
    return node.isValid() ? node : add(NodeKind::Empty, types.voidType());
}

Local NodeBuilder::addLocal(Name name, Type type, bool isConst, bool isParameter)
{
    body.locals.push({.name = name,
                      .type = type,
                      .isConst = isConst,
                      .isParameter = isParameter,
                      .location = location});
    return Local(body.locals.size() - 1);
}

Loop NodeBuilder::addLoop(Name label)
{
    body.loops.push({.label = label});
    return Loop(body.loops.size() - 1);
}

Node NodeBuilder::integer(const WideInt& value)
{
    body.integers.push(value.resize(std::max(LiteralBits, value.width()), Signedness::Signed));
    return add(NodeKind::Integer, {}, {}, body.integers.size() - 1);
}

Node NodeBuilder::integer(std::int64_t value)
{
    return integer(WideInt::fromSigned(LiteralBits, value));
}

Node NodeBuilder::floating(const FloatValue& value, std::string_view text)
{
    body.floats.push({.value = value, .text = std::string(text)});
    return add(NodeKind::Float, {}, {}, body.floats.size() - 1);
}

Node NodeBuilder::null()
{
    return add(NodeKind::Null, {});
}

Node NodeBuilder::list(std::span<const Node> values)
{
    if (std::ranges::any_of(values, [&](Node value) { return isInvalid(value); }))
    {
        return add(NodeKind::Invalid, {});
    }
    return addList(NodeKind::List, {}, values);
}

Node NodeBuilder::named(Name name, Node value)
{
    return isInvalid(value) ? value : add(NodeKind::Named, {}, {value}, name.index());
}

Node NodeBuilder::caseName(Name name, std::span<const Node> arguments)
{
    if (std::ranges::any_of(arguments, [&](Node value) { return isInvalid(value); }))
    {
        return add(NodeKind::Invalid, {});
    }
    return addList(NodeKind::CaseName, {}, arguments, name.index());
}

Node NodeBuilder::boolean(bool value)
{
    return add(NodeKind::Bool, types.boolType(), {}, value ? 1 : 0);
}

Node NodeBuilder::text(std::string_view content)
{
    const Type array = types.array(content.size(), types.intType(8, Signedness::Unsigned));
    return add(NodeKind::Text, types.pointer(array, {.isConst = true}), {},
               module.names.intern(content).index());
}

Node NodeBuilder::zero(Type type)
{
    if (!checkStored(type))
    {
        return add(NodeKind::Invalid, {});
    }
    if (!module.canBeZero(type))
    {
        return error(std::format("`{}` cannot start as zero, because it holds a pointer that must "
                                 "not be null",
                                 nameOf(type)));
    }
    return add(NodeKind::Zero, type);
}

Node NodeBuilder::uninit()
{
    return add(NodeKind::Uninit, {});
}

Node NodeBuilder::local(Local variable)
{
    // Without a type, there was an error about the variable.
    return !body.data(variable).type.isValid()
               ? add(NodeKind::Invalid, {})
               : add(NodeKind::Variable, body.data(variable).type, {}, variable.index());
}

Node NodeBuilder::symbol(Symbol item)
{
    if (const Function* function = module.function(item))
    {
        return add(NodeKind::Function, function->type, {}, item.index());
    }
    return add(NodeKind::Global, module.global(item)->type, {}, item.index());
}

std::optional<std::uint64_t> NodeBuilder::findCase(Type variant, Name name)
{
    const auto cases = types.variantCases(variant);
    const auto found = std::ranges::find(cases, name, &VariantCase::name);
    if (found == cases.end())
    {
        error(std::format("`{}` has no case `{}`", nameOf(variant), module.text(name)));
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(found - cases.begin());
}

SmallVector<Type, 4> NodeBuilder::partTypes(Type variant, std::uint64_t position) const
{
    const Type payload = types.variantCases(variant)[position].payload;
    switch (types.kind(payload))
    {
    case TypeKind::Void:
        return {};
    case TypeKind::Tuple:
        return SmallVector<Type, 4>(types.members(payload));
    default:
        return {payload};
    }
}

Node NodeBuilder::caseOf(Type type, Name name, std::span<const Node> arguments)
{
    for (const Node argument : arguments)
    {
        if (isInvalid(argument))
        {
            return argument;
        }
    }
    const TypeKind kind = types.kind(type);
    if (kind == TypeKind::Variant)
    {
        const std::optional<std::uint64_t> position = findCase(type, name);
        if (!position)
        {
            return add(NodeKind::Invalid, {});
        }
        const auto parts = partTypes(type, *position);
        if (arguments.size() == 1 && parts.size() > 1)
        {
            // All values at once.
            const Node value = coerce(arguments[0], types.variantCases(type)[*position].payload);
            return isInvalid(value) ? value : add(NodeKind::MakeCase, type, {value}, *position);
        }
        if (parts.size() != arguments.size())
        {
            return error(std::format("the case `{}` takes {}, not {}", module.text(name),
                                     countOf(parts.size(), "value"), arguments.size()));
        }
        const Type payload = types.variantCases(type)[*position].payload;
        if (parts.empty())
        {
            return add(NodeKind::MakeCase, type, {}, *position);
        }
        const Node value = types.kind(payload) == TypeKind::Tuple ? make(payload, arguments)
                                                                  : coerce(arguments[0], payload);
        return isInvalid(value) ? value : add(NodeKind::MakeCase, type, {value}, *position);
    }
    std::optional<WideInt> value;
    if (kind == TypeKind::Enum)
    {
        for (const Enumerator& enumerator : types.enumerators(type))
        {
            if (enumerator.name == name)
            {
                value = enumerator.value;
            }
        }
    }
    else if (kind == TypeKind::ErrorSet)
    {
        const auto names = types.errors(type);
        const auto found = std::ranges::find(names, name);
        if (found != names.end())
        {
            // Zero stands for success.
            value = WideInt(ErrorCodeBits, static_cast<std::uint64_t>(found - names.begin()) + 1);
        }
    }
    else
    {
        return error(
            std::format("`{}` has no names such as `.{}`", nameOf(type), module.text(name)));
    }
    if (!value)
    {
        return error(std::format("`{}` has no `{}`", nameOf(type), module.text(name)));
    }
    if (!arguments.empty())
    {
        return error(std::format("`{}` takes no values", module.text(name)));
    }
    body.integers.push(*value);
    return add(NodeKind::Integer, type, {}, body.integers.size() - 1);
}

Node NodeBuilder::make(Type type, std::span<const Node> values)
{
    const Node items = list(values);
    return isInvalid(items) ? items : coerceList(items, type);
}

// The alignment that a pointer promises. Zero if it is not known.
std::uint64_t NodeBuilder::alignmentOf(Type pointer) const
{
    const std::uint64_t written = types.pointerOptions(pointer).alignment;
    if (written != 0)
    {
        return written;
    }
    const auto layout = module.typeLayouts.layout(types.element(pointer));
    return layout ? layout->alignment : 0;
}

bool NodeBuilder::converts(Type from, Type to) const
{
    if (!from.isValid() || !to.isValid() || from == to)
    {
        return true;
    }
    const TypeKind source = types.kind(from);
    const TypeKind target = types.kind(to);
    if (source == TypeKind::Never)
    {
        return true;
    }
    if (target == TypeKind::ErrorResult)
    {
        return from == types.errorSet(to) || converts(from, types.element(to));
    }
    if (source == TypeKind::Slice && target == TypeKind::Slice)
    {
        return types.element(from) == types.element(to) && types.isConstSlice(to);
    }
    if (source != TypeKind::Pointer)
    {
        return false;
    }
    const PointerOptions options = types.pointerOptions(from);
    const Type pointee = types.element(from);
    const bool isArray = types.kind(pointee) == TypeKind::Array;
    if (target == TypeKind::Slice)
    {
        return isArray && !options.isNullable && options.addressSpace == 0 &&
               types.element(pointee) == types.element(to) &&
               (types.isConstSlice(to) || !options.isConst);
    }
    if (target != TypeKind::Pointer)
    {
        return false;
    }
    const PointerOptions wanted = types.pointerOptions(to);
    const Type element = types.element(to);
    const bool hasSameTarget = pointee == element || (isArray && types.element(pointee) == element);
    const bool isAligned = options.alignment == wanted.alignment ||
                           (alignmentOf(to) != 0 && alignmentOf(from) >= alignmentOf(to));
    return hasSameTarget && isAligned && options.addressSpace == wanted.addressSpace &&
           (wanted.isNullable || !options.isNullable) && (wanted.isConst || !options.isConst);
}

Node NodeBuilder::convertTo(Conversion conversion, Type type, Node operand)
{
    return addAt(operand, NodeKind::Convert, type, {operand}, 0,
                 static_cast<std::uint8_t>(conversion));
}

Node NodeBuilder::coerce(Node node, Type type)
{
    if (isInvalid(node) || !type.isValid())
    {
        return isInvalid(node) ? node : add(NodeKind::Invalid, {});
    }
    if (isUntyped(node))
    {
        return coerceLiteral(node, type);
    }
    const Type from = typeOf(node);
    if (from == type)
    {
        return node;
    }
    if (!converts(from, type))
    {
        const auto isNumber = [&](Type item)
        { return types.isInteger(item) || types.kind(item) == TypeKind::Float; };
        const bool canCast = isNumber(from) && isNumber(type);
        return errorAt(node,
                       std::format("expected `{}`, but this is `{}`{}", nameOf(type), nameOf(from),
                                   canCast ? std::format("; `as {}` converts it", nameOf(type))
                                           : std::string()));
    }
    if (isNever(node))
    {
        return convertTo(Conversion::FromNever, type, node);
    }
    switch (types.kind(type))
    {
    case TypeKind::ErrorResult:
        return from == types.errorSet(type)
                   ? convertTo(Conversion::ErrorToResult, type, node)
                   : convertTo(Conversion::ValueToResult, type, coerce(node, types.element(type)));
    case TypeKind::Slice:
        return convertTo(typeKind(node) == TypeKind::Pointer ? Conversion::ArrayToSlice
                                                             : Conversion::Requalify,
                         type, node);
    default:
        return convertTo(Conversion::Requalify, type, node);
    }
}

Node NodeBuilder::coerceLiteral(Node node, Type type)
{
    const NodeKind kind = kindOf(node);
    const TypeKind wanted = types.kind(type);
    const NodeData item = data(node);
    if (kind == NodeKind::Select)
    {
        const Node chosen = body.child(node, 0);
        const Node left = coerce(body.child(node, 1), type);
        const Node right = coerce(body.child(node, 2), type);
        return anyInvalid({left, right})
                   ? add(NodeKind::Invalid, {})
                   : addAt(node, NodeKind::Select, type, {chosen, left, right});
    }
    if (kind == NodeKind::Match || kind == NodeKind::MatchCase)
    {
        const SmallVector<Node, 8> old(body.children(node));
        SmallVector<Node, 8> children;
        for (std::size_t index = 0; index < old.size(); ++index)
        {
            // The first child of a match is the variant. The last one of a case is its value.
            const bool isValue = kind == NodeKind::Match ? index != 0 : index + 1 == old.size();
            children.push(isValue ? (isUntyped(old[index]) || kind == NodeKind::MatchCase
                                         ? coerce(old[index], type)
                                         : coerceCase(old[index], type))
                                  : old[index]);
            if (isInvalid(children.back()))
            {
                return children.back();
            }
        }
        const SourceLocation outer = location;
        location = item.location;
        const Node result = addList(kind, type, children, item.number);
        location = outer;
        return result;
    }
    if ((kind == NodeKind::Unary || kind == NodeKind::Binary) && wanted != TypeKind::ErrorResult)
    {
        const Node first = coerce(body.child(node, 0), type);
        const SourceLocation outer = location;
        location = item.location;
        const Node result = kind == NodeKind::Unary ? unary(item.detailAs<UnaryOperator>(), first)
                                                    : binary(item.detailAs<BinaryOperator>(), first,
                                                             body.child(node, 1));
        location = outer;
        return result;
    }
    if (wanted == TypeKind::ErrorResult)
    {
        if (kind == NodeKind::CaseName)
        {
            const auto names = types.errors(types.errorSet(type));
            if (std::ranges::find(names, Name(item.number)) != names.end())
            {
                return coerce(coerceLiteral(node, types.errorSet(type)), type);
            }
        }
        const Node value = coerceLiteral(node, types.element(type));
        return isInvalid(value) ? value : convertTo(Conversion::ValueToResult, type, value);
    }
    const SourceLocation outer = location;
    location = item.location;
    Node result;
    switch (kind)
    {
    case NodeKind::Integer:
        result = wanted == TypeKind::Float ? coerceFloat(node, type) : coerceInteger(node, type);
        break;
    case NodeKind::Float:
        result = coerceFloat(node, type);
        break;
    case NodeKind::Null:
        result =
            wanted == TypeKind::Pointer && types.pointerOptions(type).isNullable
                ? add(NodeKind::Null, type)
            : wanted == TypeKind::Pointer
                ? error(std::format("`{}` is never null; `?{}` may be", nameOf(type), nameOf(type)))
                : error(std::format("expected `{}`, but this is null", nameOf(type)));
        break;
    case NodeKind::List:
        // Nothing at all is the short way to write zero.
        result = item.childCount == 0 ? zero(type) : coerceList(node, type);
        break;
    case NodeKind::Uninit:
        result = add(NodeKind::Uninit, type);
        break;
    case NodeKind::CaseName:
        result = caseOf(type, Name(item.number), SmallVector<Node, 4>(body.children(node)));
        break;
    default:
        result = error("this has no value");
        break;
    }
    location = outer;
    return result;
}

// A case of a match whose value already had a type.
Node NodeBuilder::coerceCase(Node node, Type type)
{
    if (typeOf(node) == type)
    {
        return node;
    }
    SmallVector<Node, 8> children(body.children(node));
    children.back() = coerce(children.back(), type);
    if (isInvalid(children.back()))
    {
        return children.back();
    }
    const SourceLocation outer = location;
    location = body.location(node);
    const Node result = addList(NodeKind::MatchCase, type, children, data(node).number);
    location = outer;
    return result;
}

Node NodeBuilder::coerceInteger(Node node, Type type)
{
    if (!types.isInteger(type))
    {
        return error(std::format("expected `{}`, but this is a number", nameOf(type)));
    }
    const std::uint32_t bits = bitsOf(type);
    const WideInt value = body.integer(node);
    const bool isUnsigned = types.signedness(type) == Signedness::Unsigned;
    const bool fits =
        isUnsigned ? !value.isNegative() && value.activeBits() <= bits : value.signedBits() <= bits;
    if (!fits)
    {
        return error(std::format("{} does not fit into `{}`", value.toString(Signedness::Signed),
                                 nameOf(type)));
    }
    body.integers.push(value.resize(bits, Signedness::Signed));
    return add(NodeKind::Integer, type, {}, body.integers.size() - 1);
}

Node NodeBuilder::coerceFloat(Node node, Type type)
{
    if (types.kind(type) != TypeKind::Float)
    {
        return error(
            std::format("expected `{}`, but this is a number with a fraction", nameOf(type)));
    }
    const FloatKind kind = types.floatKind(type);
    const std::uint64_t position = data(node).number;
    FloatValue value(kind);
    if (kindOf(node) == NodeKind::Integer)
    {
        const FloatResult exact =
            FloatValue::fromInt(kind, body.integers[position], Signedness::Signed);
        if (exact.flags.any())
        {
            return error(std::format("`{}` cannot hold {} exactly", nameOf(type),
                                     body.integers[position].toString(Signedness::Signed)));
        }
        value = exact.value;
    }
    else
    {
        const Body::FloatLiteral& literal = body.floats[position];
        const FloatResult rounded = literal.text.empty() ? literal.value.convert(kind)
                                                         : *FloatValue::parse(literal.text, kind);
        if (rounded.flags.overflow)
        {
            return error(std::format("this number is too large for `{}`", nameOf(type)));
        }
        value = rounded.value;
    }
    body.floats.push({.value = value, .text = {}});
    return add(NodeKind::Float, type, {}, body.floats.size() - 1);
}

Node NodeBuilder::coerceList(Node node, Type type)
{
    const SmallVector<Node, 8> items(body.children(node));
    const TypeKind kind = types.kind(type);
    const bool hasNames = !items.empty() && kindOf(items[0]) == NodeKind::Named;
    SmallVector<Node, 8> values;
    const auto takeAll = [&](std::size_t count, std::string_view word, const auto& typeAt)
    {
        if (items.size() != count)
        {
            return error(std::format("`{}` has {}, but this list has {}", nameOf(type),
                                     countOf(count, word), items.size()));
        }
        for (std::size_t index = 0; index < count; ++index)
        {
            values.push(coerce(items[index], typeAt(index)));
            if (isInvalid(values.back()))
            {
                return values.back();
            }
        }
        return addList(NodeKind::Make, type, values);
    };
    if (hasNames && kind != TypeKind::Struct && kind != TypeKind::Union)
    {
        return error(std::format("`{}` has no fields with names", nameOf(type)));
    }
    switch (kind)
    {
    case TypeKind::Array:
    case TypeKind::Vector:
        if (kind == TypeKind::Vector && types.isScalable(type))
        {
            break;
        }
        return takeAll(types.count(type), "element",
                       [&](std::size_t) { return types.element(type); });
    case TypeKind::Tuple:
        return takeAll(types.members(type).size(), "member",
                       [&](std::size_t index) { return types.members(type)[index]; });
    case TypeKind::Struct:
    case TypeKind::Union:
    {
        const auto fields = types.fields(type);
        if (kind == TypeKind::Struct && !hasNames)
        {
            return takeAll(fields.size(), "field",
                           [&](std::size_t index) { return fields[index].type; });
        }
        if (kind == TypeKind::Union && (!hasNames || items.size() != 1))
        {
            return error("a union needs exactly one field, such as `{.x = 1}`");
        }
        values.resize(fields.size());
        std::uint64_t last = 0;
        for (const Node item : items)
        {
            if (kindOf(item) != NodeKind::Named)
            {
                return errorAt(item, "either all fields have a name here, or none");
            }
            const Name name(data(item).number);
            const auto found = std::ranges::find(fields, name, &Field::name);
            if (found == fields.end())
            {
                return errorAt(
                    item, std::format("`{}` has no field `{}`", nameOf(type), module.text(name)));
            }
            last = static_cast<std::uint64_t>(found - fields.begin());
            if (values[last].isValid())
            {
                return errorAt(item, std::format("`{}` has a value already", module.text(name)));
            }
            values[last] = coerce(body.child(item, 0), found->type);
            if (isInvalid(values[last]))
            {
                return values[last];
            }
        }
        if (kind == TypeKind::Union)
        {
            return add(NodeKind::Make, type, {values[last]}, last);
        }
        for (std::size_t index = 0; index < fields.size(); ++index)
        {
            if (!values[index].isValid())
            {
                values[index] = zero(fields[index].type);
                if (isInvalid(values[index]))
                {
                    return values[index];
                }
            }
        }
        return addList(NodeKind::Make, type, values);
    }
    default:
        break;
    }
    return error(std::format("`{}` is not made of several values", nameOf(type)));
}

bool NodeBuilder::unify(Node& left, Node& right)
{
    if (anyInvalid({left, right}))
    {
        return false;
    }
    if (isUntyped(left) != isUntyped(right))
    {
        Node& literal = isUntyped(left) ? left : right;
        const Type other = isUntyped(left) ? typeOf(right) : typeOf(left);
        // Comparing with null needs a pointer that can be null.
        literal = coerce(literal, other);
        return !isInvalid(literal);
    }
    if (isUntyped(left) || typeOf(left) == typeOf(right))
    {
        return true;
    }
    if (converts(typeOf(left), typeOf(right)))
    {
        left = coerce(left, typeOf(right));
        return true;
    }
    if (converts(typeOf(right), typeOf(left)))
    {
        right = coerce(right, typeOf(left));
        return true;
    }
    error(std::format("the two sides have different types: `{}` and `{}`", nameOf(typeOf(left)),
                      nameOf(typeOf(right))));
    return false;
}

Node NodeBuilder::settle(Node node)
{
    if (!isUntyped(node))
    {
        return node;
    }
    switch (kindOf(node))
    {
    case NodeKind::Integer:
        return errorAt(node, "this number needs a type here, such as `1 as i32`");
    case NodeKind::Float:
        return errorAt(node, "this number needs a type here, such as `1.5 as f64`");
    case NodeKind::Null:
        return errorAt(node, "`null` needs a type here");
    case NodeKind::List:
    {
        // A tuple can take its type from its members.
        SmallVector<Type, 4> members;
        for (const Node item : body.children(node))
        {
            if (!typeOf(item).isValid())
            {
                return errorAt(item, "this needs a type here");
            }
            members.push(typeOf(item));
        }
        return coerceList(node, types.tuple(members));
    }
    case NodeKind::Unary:
    case NodeKind::Binary:
        return settle(body.child(node, 0));
    case NodeKind::Select:
    case NodeKind::Match:
    {
        // The first child decides between the others.
        const SmallVector<Node, 8> alternatives(body.children(node).subspan(1));
        const std::optional<Node> wrong = findMismatch(alternatives);
        if (!wrong)
        {
            return errorAt(node, "the type of this value is not clear here");
        }
        const std::string other = nameOf(preferredType(alternatives));
        return errorAt(*wrong, isUntyped(*wrong)
                                   ? std::format("the other choice is `{}`", other)
                                   : std::format("this is `{}`, but the other choice is `{}`",
                                                 nameOf(typeOf(*wrong)), other));
    }
    default:
        return errorAt(node, "the type of this value is not clear here");
    }
}

Node NodeBuilder::foldLiterals(BinaryOperator operation, Node left, Node right)
{
    using enum BinaryOperator;
    const auto isNumber = [&](Node node)
    { return kindOf(node) == NodeKind::Integer || kindOf(node) == NodeKind::Float; };
    if (!isNumber(left) || !isNumber(right))
    {
        if (isOpenNumber(left) && isOpenNumber(right))
        {
            return add(NodeKind::Binary, {}, {left, right}, 0,
                       static_cast<std::uint8_t>(operation));
        }
        const Node wrong = isNumber(left) ? right : left;
        return errorAt(wrong, "expected a number");
    }
    if (kindOf(left) == NodeKind::Integer && kindOf(right) == NodeKind::Integer)
    {
        const WideInt first = body.integer(left);
        const WideInt second = body.integer(right);
        const auto amount = second.toUnsigned();
        const bool isShift = operation == ShiftLeft || operation == ShiftRight;
        if (isShift && (second.isNegative() || !amount || *amount >= LiteralBits))
        {
            return error("the amount of this shift is out of range");
        }
        if ((operation == Divide || operation == Remainder) && second.isZero())
        {
            return error("division by zero");
        }
        const auto shift = static_cast<std::uint32_t>(amount.value_or(0));
        WideInt result;
        bool overflowed = false;
        switch (operation)
        {
        case Add:
            result = first + second;
            break;
        case Subtract:
            result = first - second;
            break;
        case Multiply:
        {
            const auto product = first.multiplyOverflowing(second, Signedness::Signed);
            result = product.value;
            overflowed = product.overflowed;
            break;
        }
        case Divide:
            result = first.divide(second, Signedness::Signed).quotient;
            break;
        case Remainder:
            result = first.divide(second, Signedness::Signed).remainder;
            break;
        case And:
            result = first & second;
            break;
        case Or:
            result = first | second;
            break;
        case Xor:
            result = first ^ second;
            break;
        case ShiftLeft:
            result = first.shiftLeft(shift);
            overflowed = result.shiftRight(shift, Signedness::Signed) != first;
            break;
        case ShiftRight:
            result = first.shiftRight(shift, Signedness::Signed);
            break;
        }
        return overflowed || result.signedBits() >= LiteralBits - 1
                   ? error("the result of this calculation is too large")
                   : integer(result);
    }
    const auto toFloat = [&](Node node)
    {
        return kindOf(node) == NodeKind::Float
                   ? body.floating(node)
                   : FloatValue::fromInt(FloatKind::F128, body.integer(node), Signedness::Signed)
                         .value;
    };
    const FloatValue first = toFloat(left);
    const FloatValue second = toFloat(right);
    switch (operation)
    {
    case Add:
        return floating(first.add(second).value);
    case Subtract:
        return floating(first.subtract(second).value);
    case Multiply:
        return floating(first.multiply(second).value);
    case Divide:
        return second.isZero() ? error("division by zero") : floating(first.divide(second).value);
    default:
        return error("this operator only works with integers");
    }
}

} // namespace blitz::hil
