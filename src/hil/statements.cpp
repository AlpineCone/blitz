#include "blitz/hil/nodeBuilder.hpp"

#include <algorithm>
#include <format>
#include <utility>
#include <vector>

namespace blitz::hil
{

Type NodeBuilder::flowOf(std::span<const Node> alternatives) const
{
    return std::ranges::all_of(alternatives, [&](Node item) { return isNever(item); })
               ? types.neverType()
               : types.voidType();
}

Node NodeBuilder::block(std::span<const Node> statements)
{
    const bool endsEarly =
        std::ranges::any_of(statements, [&](Node item) { return isNever(item); });
    return addList(NodeKind::Block, endsEarly ? types.neverType() : types.voidType(), statements);
}

Node NodeBuilder::declare(Local item, Node value)
{
    const LocalData& info = body.data(item);
    if (!checkStored(info.type))
    {
        return add(NodeKind::Invalid, {});
    }
    if (!value.isValid())
    {
        return info.isConst ? error("a constant needs a value")
                            : add(NodeKind::Declare, types.voidType(), {}, item.index());
    }
    value = coerce(value, info.type);
    return isInvalid(value)
               ? value
               : add(NodeKind::Declare, isNever(value) ? types.neverType() : types.voidType(),
                     {value}, item.index());
}

Node NodeBuilder::unpack(Node tuple, std::span<const Local> variables)
{
    tuple = settle(tuple);
    if (isInvalid(tuple))
    {
        return tuple;
    }
    if (typeKind(tuple) != TypeKind::Tuple)
    {
        return errorAt(tuple, std::format("only tuples can be taken apart, but this is `{}`",
                                          nameOf(typeOf(tuple))));
    }
    const auto members = types.members(typeOf(tuple));
    if (members.size() != variables.size())
    {
        return error(
            std::format("this tuple has {} members, not {}", members.size(), variables.size()));
    }
    SmallVector<Node, 8> children;
    children.push(tuple);
    for (std::size_t index = 0; index < members.size(); ++index)
    {
        const Type wanted = body.data(variables[index]).type;
        if (wanted != members[index])
        {
            return error(std::format("member {} of this tuple is `{}`, not `{}`", index,
                                     nameOf(members[index]), nameOf(wanted)));
        }
        children.push(local(variables[index]));
    }
    return addList(NodeKind::Unpack, types.voidType(), children);
}

Node NodeBuilder::assign(Node place, Node value)
{
    if (anyInvalid({place, value}))
    {
        return add(NodeKind::Invalid, {});
    }
    if (isUntyped(place) || !hasPlace(place))
    {
        return errorAt(place, "only variables and memory can be assigned to");
    }
    if (!isWritable(place))
    {
        return errorAt(place, "this is constant, so it cannot change");
    }
    value = coerce(value, typeOf(place));
    return isInvalid(value) ? value : add(NodeKind::Assign, types.voidType(), {place, value});
}

Node NodeBuilder::update(BinaryOperator operation, Node place, Node value)
{
    // The operation is built once to check the types and to convert the value.
    const Node result = binary(operation, place, value);
    if (isInvalid(result))
    {
        return result;
    }
    if (isUntyped(place) || !hasPlace(place))
    {
        return errorAt(place, "only variables and memory can be assigned to");
    }
    if (!isWritable(place))
    {
        return errorAt(place, "this is constant, so it cannot change");
    }
    if (typeOf(result) != typeOf(place))
    {
        return error(std::format("the result is `{}`, but the variable is `{}`",
                                 nameOf(typeOf(result)), nameOf(typeOf(place))));
    }
    const Node converted = body.child(result, 1);
    return add(NodeKind::Update, types.voidType(), {place, converted}, 0,
               static_cast<std::uint8_t>(operation));
}

Node NodeBuilder::ifThen(Node chosen, Node whenTrue, Node whenFalse)
{
    chosen = condition(chosen);
    if (isInvalid(chosen) || isInvalid(whenTrue) || (whenFalse.isValid() && isInvalid(whenFalse)))
    {
        return add(NodeKind::Invalid, {});
    }
    whenFalse = emptyIfInvalid(whenFalse);
    const Node branches[] = {whenTrue, whenFalse};
    return add(NodeKind::If, flowOf(branches), {chosen, whenTrue, whenFalse});
}

Node NodeBuilder::whileLoop(Loop loop, Node chosen, Node content)
{
    chosen = condition(chosen);
    if (anyInvalid({chosen, content}))
    {
        return add(NodeKind::Invalid, {});
    }
    const bool isEndless =
        kindOf(chosen) == NodeKind::Bool && data(chosen).number != 0 && !body.data(loop).hasBreak;
    return add(NodeKind::While, isEndless ? types.neverType() : types.voidType(), {chosen, content},
               loop.index());
}

Node NodeBuilder::forLoop(Loop loop, Node start, Node chosen, Node step, Node content)
{
    chosen = chosen.isValid() ? condition(chosen) : boolean(true);
    start = emptyIfInvalid(start);
    step = emptyIfInvalid(step);
    if (anyInvalid({start, chosen, step, content}))
    {
        return add(NodeKind::Invalid, {});
    }
    const bool isEndless =
        kindOf(chosen) == NodeKind::Bool && data(chosen).number != 0 && !body.data(loop).hasBreak;
    return add(NodeKind::For, isEndless ? types.neverType() : types.voidType(),
               {start, chosen, step, content}, loop.index());
}

Node NodeBuilder::forEach(Loop loop, Local value, std::optional<Local> position, Node values,
                          Node content)
{
    values = reach(values);
    if (anyInvalid({values, content}))
    {
        return add(NodeKind::Invalid, {});
    }
    const Type type = typeOf(values);
    if (types.kind(type) != TypeKind::Slice && types.kind(type) != TypeKind::Array)
    {
        return errorAt(values, std::format("only arrays and slices have elements, but this is "
                                           "`{}`",
                                           nameOf(type)));
    }
    if (types.element(type) != body.data(value).type)
    {
        return error(std::format("the elements are `{}`, not `{}`", nameOf(types.element(type)),
                                 nameOf(body.data(value).type)));
    }
    if (position && body.data(*position).type != types.pointerInt(Signedness::Unsigned))
    {
        return error("the index needs the type `usize`");
    }
    const Node indexNode = position ? local(*position) : emptyIfInvalid({});
    return add(NodeKind::ForEach, types.voidType(), {local(value), indexNode, values, content},
               loop.index());
}

Node NodeBuilder::forRange(Loop loop, Local counter, Node start, Node end, Node content)
{
    const Type type = body.data(counter).type;
    if (!types.isInteger(type))
    {
        return error(std::format("a range counts with integers, not `{}`", nameOf(type)));
    }
    start = coerce(start, type);
    end = coerce(end, type);
    return anyInvalid({start, end, content})
               ? add(NodeKind::Invalid, {})
               : add(NodeKind::ForRange, types.voidType(), {local(counter), start, end, content},
                     loop.index());
}

Node NodeBuilder::range(Node first, Node last)
{
    return anyInvalid({first, last}) ? add(NodeKind::Invalid, {})
                                     : add(NodeKind::Range, {}, {first, last});
}

Node NodeBuilder::switchCase(Type type, std::span<const Node> labels, Node content)
{
    SmallVector<Node, 8> children;
    const auto addLabel = [&](Node label)
    {
        const Node value = coerce(label, type);
        if (!isInvalid(value) && !constantInteger(value))
        {
            return errorAt(label, "a case needs a constant value");
        }
        return value;
    };
    for (Node label : labels)
    {
        if (kindOf(label) == NodeKind::Range)
        {
            const Node first = addLabel(body.child(label, 0));
            const Node last = addLabel(body.child(label, 1));
            label = anyInvalid({first, last}) ? add(NodeKind::Invalid, {})
                                              : addAt(label, NodeKind::Range, type, {first, last});
        }
        else
        {
            label = addLabel(label);
        }
        if (isInvalid(label))
        {
            return label;
        }
        children.push(label);
    }
    if (isInvalid(content))
    {
        return content;
    }
    children.push(content);
    return addList(NodeKind::SwitchCase, typeOf(content), children);
}

// Every value of the type has to belong to exactly one case.
bool NodeBuilder::checkCoverage(Type type, std::span<const Node> cases)
{
    const TypeKind kind = types.kind(type);
    const Type number = kind == TypeKind::Enum ? types.element(type) : type;
    const Signedness signedness =
        types.isInteger(number) ? types.signedness(number) : Signedness::Unsigned;

    struct Interval
    {
        WideInt first;
        WideInt last;
        Node place;
    };

    std::vector<Interval> intervals;
    std::size_t elseCount = 0;
    for (const Node item : cases)
    {
        const auto children = body.children(item);
        elseCount += children.size() == 1 ? 1U : 0U;
        for (const Node label : children.first(children.size() - 1))
        {
            const bool isRange = kindOf(label) == NodeKind::Range;
            const Node first = isRange ? body.child(label, 0) : label;
            const Node last = isRange ? body.child(label, 1) : label;
            const auto start = constantInteger(first);
            const auto end = constantInteger(last);
            if (!start || !end)
            {
                continue; // `switchCase` allows only constants.
            }
            intervals.push_back({*start, *end, label});
            if (intervals.back().first.compare(intervals.back().last, signedness) > 0)
            {
                errorAt(label, "this range is empty");
                return false;
            }
        }
    }
    if (elseCount > 1)
    {
        error("a switch can only have one `else`");
        return false;
    }
    std::ranges::stable_sort(intervals, [&](const Interval& left, const Interval& right)
    { return left.first.compare(right.first, signedness) < 0; });
    for (std::size_t index = 1; index < intervals.size(); ++index)
    {
        if (intervals[index].first.compare(intervals[index - 1].last, signedness) <= 0)
        {
            errorAt(intervals[index].place, "another case has this value already");
            return false;
        }
    }
    if (elseCount == 1)
    {
        return true;
    }
    const auto isCovered = [&](const WideInt& value)
    {
        return std::ranges::any_of(intervals, [&](const Interval& interval)
        {
            return interval.first.compare(value, signedness) <= 0 &&
                   interval.last.compare(value, signedness) >= 0;
        });
    };
    if (kind == TypeKind::Enum)
    {
        for (const Enumerator& item : types.enumerators(type))
        {
            if (!isCovered(item.value))
            {
                error(std::format("this switch has no case for `{}`", module.text(item.name)));
                return false;
            }
        }
        return true;
    }
    if (kind == TypeKind::ErrorSet)
    {
        const auto names = types.errors(type);
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            if (!isCovered(WideInt(ErrorCodeBits, index + 1)))
            {
                error(std::format("this switch has no case for `{}`", module.text(names[index])));
                return false;
            }
        }
        return true;
    }
    const std::uint32_t bits = kind == TypeKind::Bool ? 1 : bitsOf(type);
    WideInt next = WideInt::smallest(bits, signedness);
    const WideInt largest = WideInt::largest(bits, signedness);
    for (const Interval& interval : intervals)
    {
        if (interval.first != next)
        {
            break;
        }
        if (interval.last == largest)
        {
            return true;
        }
        next = interval.last + WideInt::one(bits);
    }
    error(kind == TypeKind::Bool
              ? std::string("this switch needs a case for `true` and `false`, or `else`")
              : std::format("this switch has no case for {}; add it or `else`",
                            next.toString(signedness)));
    return false;
}

Node NodeBuilder::switchOn(Node value, std::span<const Node> cases)
{
    value = settle(value);
    if (isInvalid(value) || std::ranges::any_of(cases, [&](Node item) { return isInvalid(item); }))
    {
        return add(NodeKind::Invalid, {});
    }
    const TypeKind kind = typeKind(value);
    if (!types.isInteger(typeOf(value)) && kind != TypeKind::Enum && kind != TypeKind::Bool &&
        kind != TypeKind::ErrorSet)
    {
        return errorAt(value,
                       std::format("a switch does not work with `{}`{}", nameOf(typeOf(value)),
                                   kind == TypeKind::Variant ? "; use `match`" : ""));
    }
    if (!checkCoverage(typeOf(value), cases))
    {
        return add(NodeKind::Invalid, {});
    }
    SmallVector<Node, 8> children;
    children.push(value);
    children.append(cases);
    // A case that continues into the next one also counts as `never`.
    return addList(NodeKind::Switch, flowOf(cases), children);
}

Node NodeBuilder::matchCase(Type variant, Name name, std::span<const Local> parts, Node content)
{
    const auto position = findCase(variant, name);
    if (!position || isInvalid(content))
    {
        return add(NodeKind::Invalid, {});
    }
    SmallVector<Node, 4> children;
    for (const Local part : parts)
    {
        children.push(local(part));
    }
    children.push(content);
    return addList(NodeKind::MatchCase, typeOf(content), children, *position);
}

Node NodeBuilder::matchElse(Node content)
{
    return isInvalid(content) ? content
                              : add(NodeKind::MatchCase, typeOf(content), {content}, ElseCase);
}

Node NodeBuilder::matchOn(Node variant, std::span<const Node> cases)
{
    variant = settle(variant);
    if (isInvalid(variant) ||
        std::ranges::any_of(cases, [&](Node item) { return isInvalid(item); }))
    {
        return add(NodeKind::Invalid, {});
    }
    if (typeKind(variant) != TypeKind::Variant)
    {
        return errorAt(variant, std::format("`match` works with variants, but this is `{}`",
                                            nameOf(typeOf(variant))));
    }
    const auto choices = types.variantCases(typeOf(variant));
    std::vector<bool> isCovered(choices.size());
    bool hasElse = false;
    for (const Node item : cases)
    {
        const std::uint64_t position = data(item).number;
        const bool isRepeated = position == ElseCase ? hasElse : isCovered[position];
        if (isRepeated)
        {
            return errorAt(item, "this case is there already");
        }
        if (position == ElseCase)
        {
            hasElse = true;
        }
        else
        {
            isCovered[position] = true;
        }
    }
    const auto missing = std::ranges::find(isCovered, false);
    if (!hasElse && missing != isCovered.end())
    {
        const auto position = static_cast<std::size_t>(missing - isCovered.begin());
        return error(
            std::format("this match has no case for `{}`", module.text(choices[position].name)));
    }
    const std::optional<Type> type = commonType(cases);
    if (!type)
    {
        return add(NodeKind::Invalid, {});
    }
    SmallVector<Node, 8> children;
    children.push(variant);
    for (const Node item : cases)
    {
        children.push(type->isValid() && !isNever(item) ? coerceCase(item, *type) : item);
        if (isInvalid(children.back()))
        {
            return children.back();
        }
    }
    return addList(NodeKind::Match, *type, children);
}

Node NodeBuilder::breakLoop(Loop loop)
{
    body.loops[loop.index()].hasBreak = true;
    return add(NodeKind::Break, types.neverType(), {}, loop.index());
}

Node NodeBuilder::continueLoop(Loop loop)
{
    return add(NodeKind::Continue, types.neverType(), {}, loop.index());
}

Node NodeBuilder::fallthrough()
{
    return add(NodeKind::Fallthrough, types.neverType());
}

Node NodeBuilder::returnValue(Node value)
{
    if (!resultType.isValid())
    {
        return error("only functions can return");
    }
    const Type content =
        types.kind(resultType) == TypeKind::ErrorResult ? types.element(resultType) : resultType;
    if (types.kind(resultType) == TypeKind::Never)
    {
        return error("this function never returns");
    }
    if (!value.isValid())
    {
        return types.kind(content) == TypeKind::Void
                   ? add(NodeKind::Return, types.neverType())
                   : error(std::format("this function returns `{}`", nameOf(resultType)));
    }
    if (!isInvalid(value) && types.kind(resultType) == TypeKind::Void &&
        (isUntyped(value) || typeKind(value) != TypeKind::Void))
    {
        return errorAt(value, "this function returns nothing");
    }
    value = coerce(value, resultType);
    return isInvalid(value) ? value : add(NodeKind::Return, types.neverType(), {value});
}

Node NodeBuilder::defer(Node content)
{
    return isInvalid(content) ? content : add(NodeKind::Defer, types.voidType(), {content});
}

Node NodeBuilder::statement(Node expression)
{
    if (isInvalid(expression))
    {
        return expression;
    }
    if (isUntyped(expression))
    {
        return errorAt(expression, "nothing uses this value");
    }
    if (kindOf(expression) >= NodeKind::Block || isNever(expression))
    {
        if (kindOf(expression) == NodeKind::Match && typeKind(expression) != TypeKind::Void &&
            !isNever(expression))
        {
            return errorAt(expression, "nothing uses the value of this match");
        }
        return expression;
    }
    Node inner = expression;
    while (kindOf(inner) == NodeKind::Rule)
    {
        inner = body.child(inner, 0);
    }
    const NodeKind kind = kindOf(inner);
    const bool hasEffect = kind == NodeKind::Call || kind == NodeKind::Try ||
                           kind == NodeKind::Catch || kind == NodeKind::Select ||
                           (kind == NodeKind::Builtin &&
                            data(inner).detailAs<BuiltinKind>() >= BuiltinKind::MemoryCopy);
    if (!hasEffect)
    {
        return errorAt(expression, "nothing uses this value");
    }
    if (typeKind(expression) == TypeKind::ErrorResult)
    {
        return errorAt(expression, "this error is ignored; use `try` or `catch`");
    }
    return expression;
}

} // namespace blitz::hil
