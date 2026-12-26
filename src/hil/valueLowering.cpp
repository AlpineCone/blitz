#include "blitz/hil/builtins.hpp"
#include "hil/functionLowering.hpp"
#include "hil/matchLowering.hpp"

#include <algorithm>
#include <bit>
#include <utility>

namespace blitz::hil
{
namespace
{

struct ComparePredicates
{
    lil::IntPredicate signedInts;
    lil::IntPredicate unsignedInts;
    lil::FloatPredicate floats;
};

ComparePredicates predicatesOf(Comparison comparison)
{
    using enum lil::IntPredicate;
    using enum lil::FloatPredicate;
    switch (comparison)
    {
    case Comparison::Equal:
        return {Equal, Equal, OrderedEqual};
    case Comparison::NotEqual:
        return {NotEqual, NotEqual, UnorderedNotEqual};
    case Comparison::Less:
        return {LessS, LessU, OrderedLess};
    case Comparison::LessEqual:
        return {LessEqualS, LessEqualU, OrderedLessEqual};
    case Comparison::Greater:
        return {GreaterS, GreaterU, OrderedGreater};
    case Comparison::GreaterEqual:
        return {GreaterEqualS, GreaterEqualU, OrderedGreaterEqual};
    }
    std::unreachable();
}

lil::Opcode floatOpcode(BinaryOperator operation)
{
    switch (operation)
    {
    case BinaryOperator::Add:
        return lil::Opcode::FAdd;
    case BinaryOperator::Subtract:
        return lil::Opcode::FSub;
    case BinaryOperator::Multiply:
        return lil::Opcode::FMul;
    case BinaryOperator::Divide:
        return lil::Opcode::FDiv;
    default:
        return lil::Opcode::FRem;
    }
}

// The signed and unsigned form of an operation.
struct SignedPair
{
    lil::Opcode signedForm;
    lil::Opcode unsignedForm;

    [[nodiscard]] lil::Opcode choose(bool isSigned) const
    {
        return isSigned ? signedForm : unsignedForm;
    }
};

} // namespace

bool FunctionLowering::isSigned(Type type) const
{
    switch (types.kind(type))
    {
    case TypeKind::Enum:
    case TypeKind::Vector:
        return isSigned(types.element(type));
    case TypeKind::Int:
    case TypeKind::PointerInt:
        return types.signedness(type) == Signedness::Signed;
    default:
        return false;
    }
}

lil::Value FunctionLowering::word(std::uint64_t value)
{
    return function.intConstant(
        function.sizeType(),
        WideInt(64, value).resize(function.pointerBits(), Signedness::Unsigned));
}

Leaves FunctionLowering::poison(Type type)
{
    Leaves leaves;
    for (const Leaf& leaf : shapeOf(type).leaves)
    {
        leaves.push(function.poison(leaf.type));
    }
    return leaves;
}

Leaves FunctionLowering::zero(Type type)
{
    Leaves leaves;
    for (const Leaf& leaf : shapeOf(type).leaves)
    {
        const lil::Type element = leaf.type;
        leaves.push(element.holdsInts()     ? function.intConstant(element, 0)
                    : element.holdsFloats() ? function.floatConstant(element, 0.0)
                                            : function.nullPointer(element));
    }
    return leaves;
}

Leaves FunctionLowering::lowerValue(Node node)
{
    const NodeData& item = body.data(node);
    if (!isReachable)
    {
        return poison(item.type);
    }
    const SourceLocation place = item.location;
    const auto children = body.children(node);
    builder.setLocation(place);
    switch (item.kind)
    {
    case NodeKind::Integer:
        return {function.intConstant(owner.shapes.scalar(item.type), body.integer(node))};
    case NodeKind::Bool:
        return {function.intConstant(lil::Type::boolean(), item.number != 0 ? 1 : 0)};
    case NodeKind::Float:
        return {function.floatConstant(owner.shapes.scalar(item.type), body.floating(node))};
    case NodeKind::Null:
    case NodeKind::Zero:
        return zero(item.type);
    case NodeKind::Uninit:
        return poison(item.type);
    case NodeKind::Text:
        return {function.address(owner.textSymbol(Name(item.number)))};
    case NodeKind::Function:
        return {function.address(owner.symbolOf(Symbol(item.number)))};
    case NodeKind::Variable:
    case NodeKind::Global:
    case NodeKind::Deref:
        return loadPlace(lowerPlace(node), item.type);
    case NodeKind::Member:
    {
        const Type composite = typeOf(children[0]);
        if (hasPlace(node) || shapeOf(composite).isMemory)
        {
            return loadPlace(lowerPlace(node), item.type);
        }
        const Leaves all = lowerValue(children[0]);
        Leaves part;
        const std::size_t first = owner.shapes.firstLeaf(composite, item.number);
        for (std::size_t leaf = 0; leaf < shapeOf(item.type).leaves.size(); ++leaf)
        {
            part.push(all[first + leaf]);
        }
        return part;
    }
    case NodeKind::Element:
    {
        const Type composite = typeOf(children[0]);
        if (types.kind(composite) != TypeKind::Vector || hasPlace(node))
        {
            return loadPlace(lowerPlace(node), item.type);
        }
        const lil::Value vector = lowerScalar(children[0]);
        const lil::Value index = lowerIndex(children[1], word(types.count(composite)));
        return {builder.extract(vector, index)};
    }
    case NodeKind::Unary:
    {
        const auto operation = item.detailAs<UnaryOperator>();
        const lil::Value value = lowerScalar(children[0]);
        if (operation != UnaryOperator::Negate)
        {
            return {builder.invert(value)};
        }
        if (function.type(value).holdsFloats())
        {
            return {builder.unary(lil::Opcode::FNeg, value)};
        }
        // Negating follows the overflow rule like a subtraction.
        const lil::Value nothing = function.intConstant(function.type(value), 0);
        return {lowerInteger(BinaryOperator::Subtract, item.type, nothing, value, place)};
    }
    case NodeKind::Binary:
        return lowerBinary(node);
    case NodeKind::Compare:
        return {lowerCompare(node)};
    case NodeKind::And:
    case NodeKind::Or:
    case NodeKind::Is:
        return lowerFlag(node);
    case NodeKind::Convert:
        return lowerConvert(node);
    case NodeKind::AddressOf:
    {
        const Place target = lowerPlace(children[0]);
        return {target.address};
    }
    case NodeKind::SliceOf:
        return lowerSlice(node);
    case NodeKind::Make:
    {
        if (types.kind(item.type) == TypeKind::Vector)
        {
            lil::Value vector = function.poison(owner.shapes.scalar(item.type));
            for (std::size_t lane = 0; lane < children.size(); ++lane)
            {
                vector = builder.insert(vector, lowerScalar(children[lane]), word(lane));
            }
            return {vector};
        }
        Leaves leaves;
        for (const Node child : children)
        {
            leaves.append(lowerValue(child));
        }
        return leaves;
    }
    case NodeKind::Call:
        return lowerCall(node, nullptr);
    case NodeKind::Select:
    case NodeKind::Match:
    {
        const std::size_t count = shapeOf(item.type).leaves.size();
        const std::uint32_t first = addVariables(count);
        lowerChoices(node, [&](Node choice)
        {
            const Leaves leaves = lowerValue(choice);
            for (std::size_t leaf = 0; leaf < count; ++leaf)
            {
                setVariable(static_cast<std::uint32_t>(first + leaf), leaves[leaf]);
            }
        });
        return loadPlace({.kind = Place::Kind::Variables, .firstVariable = first}, item.type);
    }
    case NodeKind::Try:
        return lowerTry(node);
    case NodeKind::Catch:
        return lowerCatch(node);
    case NodeKind::Rule:
        return lowerRule(node);
    case NodeKind::Builtin:
        return lowerBuiltin(node);
    default:
        // Statements that never end, such as `return`, or a block of an error handler.
        lowerScope(node);
        return poison(item.type);
    }
}

Leaves FunctionLowering::lowerFlag(Node node)
{
    const std::uint32_t flag = addVariables(1);
    Join whenTrue = makeJoin();
    Join whenFalse = makeJoin();
    Join end = makeJoin();
    lowerCondition(node, whenTrue, whenFalse);
    bind(whenTrue);
    setVariable(flag, function.intConstant(lil::Type::boolean(), 1));
    jumpTo(end);
    bind(whenFalse);
    setVariable(flag, function.intConstant(lil::Type::boolean(), 0));
    jumpTo(end);
    bind(end);
    return isReachable ? Leaves{variables[flag]} : poison(types.boolType());
}

// Arithmetic

Leaves FunctionLowering::lowerBinary(Node node)
{
    const NodeData& item = body.data(node);
    const Node left = body.child(node, 0);
    const Node right = body.child(node, 1);
    const auto operation = item.detailAs<BinaryOperator>();
    const lil::Value first = lowerScalar(left);
    lil::Value second = lowerScalar(right);
    if (!isReachable)
    {
        return poison(item.type);
    }
    builder.setLocation(item.location);
    if (types.kind(item.type) == TypeKind::Pointer)
    {
        return {movePointer(item.type, first, typeOf(right), second,
                            operation == BinaryOperator::Subtract)};
    }
    if (operation >= BinaryOperator::ShiftLeft)
    {
        second = lowerShiftAmount(item.type, typeOf(right), second);
    }
    return {lowerArithmetic(operation, item.type, first, second, item.location)};
}

lil::Value FunctionLowering::movePointer(Type pointer, lil::Value value, Type indexType,
                                         lil::Value index, bool isNegative)
{
    const std::uint32_t bits = function.pointerBits();
    const std::uint32_t given = function.type(index).intWidth();
    if (given != bits)
    {
        const lil::Opcode opcode = given > bits          ? lil::Opcode::Trunc
                                   : isSigned(indexType) ? lil::Opcode::SExt
                                                         : lil::Opcode::ZExt;
        index = builder.convert(opcode, function.sizeType(), index);
    }
    if (isNegative)
    {
        index = builder.negate(index);
    }
    return builder.pointerAdd(value, index, shapeOf(types.element(pointer)).size);
}

lil::Value FunctionLowering::lowerShiftAmount(Type valueType, Type amountType, lil::Value amount)
{
    const lil::Type wanted = owner.shapes.scalar(valueType);
    const lil::Type given = owner.shapes.scalar(amountType);
    if (wanted == given || wanted.isVector())
    {
        return amount;
    }
    const std::uint32_t bits = wanted.intWidth();
    if (given.intWidth() < bits)
    {
        return builder.convert(lil::Opcode::ZExt, wanted, amount);
    }
    if (!std::has_single_bit(bits) || bits <= 2)
    {
        // Dropping bits would change the remainder.
        amount =
            builder.binary(lil::Opcode::RemU, amount,
                           function.intConstant(given, std::int64_t{bits}), lil::Flag::Unchecked);
    }
    return builder.convert(lil::Opcode::Trunc, wanted, amount);
}

lil::Value FunctionLowering::lowerArithmetic(BinaryOperator operation, Type type, lil::Value left,
                                             lil::Value right, SourceLocation place)
{
    return function.type(left).holdsFloats() ? builder.binary(floatOpcode(operation), left, right)
                                             : lowerInteger(operation, type, left, right, place);
}

lil::Value FunctionLowering::lowerInteger(BinaryOperator operation, Type type, lil::Value left,
                                          lil::Value right, SourceLocation place)
{
    using enum lil::Opcode;
    const bool hasSign = isSigned(type);
    const bool isPromised = rules.arithmetic == RuleKind::NoWrap;
    switch (operation)
    {
    case BinaryOperator::And:
        return builder.bitAnd(left, right);
    case BinaryOperator::Or:
        return builder.bitOr(left, right);
    case BinaryOperator::Xor:
        return builder.bitXor(left, right);
    case BinaryOperator::ShiftLeft:
    case BinaryOperator::ShiftRight:
        return builder.binary(operation == BinaryOperator::ShiftLeft ? Shl
                              : hasSign                              ? ShrS
                                                                     : ShrU,
                              left, right,
                              isPromised ? lil::Flags(lil::Flag::InRange) : lil::Flags());
    case BinaryOperator::Divide:
    case BinaryOperator::Remainder:
    {
        const SignedPair opcode =
            operation == BinaryOperator::Divide ? SignedPair{DivS, DivU} : SignedPair{RemS, RemU};
        return builder.binary(opcode.choose(hasSign), left, right,
                              isPromised ? lil::Flags(lil::Flag::Unchecked) : lil::Flags());
    }
    default:
        break;
    }

    struct Forms
    {
        lil::Opcode wrapping;
        SignedPair trapping;
        SignedPair saturating;
        SignedPair overflowing;
    };

    const Forms forms =
        operation == BinaryOperator::Add
            ? Forms{Add, {AddTrapS, AddTrapU}, {AddSatS, AddSatU}, {AddOverflowS, AddOverflowU}}
        : operation == BinaryOperator::Subtract
            ? Forms{Sub, {SubTrapS, SubTrapU}, {SubSatS, SubSatU}, {SubOverflowS, SubOverflowU}}
            : Forms{Mul, {MulTrapS, MulTrapU}, {MulSatS, MulSatU}, {MulOverflowS, MulOverflowU}};
    const bool isVector = function.type(left).isVector();
    switch (rules.arithmetic)
    {
    case RuleKind::Checked:
        if (isVector)
        {
            owner.unsupported(place, "checked arithmetic with vectors");
        }
        return builder.binary(forms.trapping.choose(hasSign), left, right);
    case RuleKind::Saturating:
        return builder.binary(forms.saturating.choose(hasSign), left, right);
    case RuleKind::Overflowing:
    {
        if (isVector)
        {
            owner.unsupported(place, "`@overflowing` with vectors");
            return left;
        }
        const auto [value, overflowed] =
            builder.binaryPair(forms.overflowing.choose(hasSign), left, right);
        const lil::Value before = variables[rules.overflowVariable];
        const auto known = function.constantBits(before);
        setVariable(rules.overflowVariable,
                    known && known->isZero() ? overflowed : builder.bitOr(before, overflowed));
        return value;
    }
    case RuleKind::NoWrap:
        return builder.binary(forms.wrapping, left, right,
                              hasSign ? lil::Flag::NoSignedWrap : lil::Flag::NoUnsignedWrap);
    default:
        return builder.binary(forms.wrapping, left, right);
    }
}

lil::Value FunctionLowering::lowerCompare(Node node)
{
    const Node left = body.child(node, 0);
    const Type type = typeOf(left);
    const lil::Value first = lowerScalar(left);
    const lil::Value second = lowerScalar(body.child(node, 1));
    const ComparePredicates predicates = predicatesOf(body.data(node).detailAs<Comparison>());
    builder.setLocation(body.location(node));
    return function.type(first).holdsFloats()
               ? builder.compare(predicates.floats, first, second)
               : builder.compare(isSigned(type) ? predicates.signedInts : predicates.unsignedInts,
                                 first, second);
}

Leaves FunctionLowering::lowerRule(Node node)
{
    const NodeData& item = body.data(node);
    const auto kind = item.detailAs<RuleKind>();
    const Node content = body.child(node, 0);
    const Rules outer = rules;
    if (kind == RuleKind::Unchecked)
    {
        rules.dropsBounds = true;
        const Leaves leaves = lowerValue(content);
        rules = outer;
        return leaves;
    }
    rules.arithmetic = kind;
    if (kind == RuleKind::Overflowing)
    {
        rules.overflowVariable = addVariables(1);
        setVariable(rules.overflowVariable, function.intConstant(lil::Type::boolean(), 0));
    }
    Leaves leaves = lowerValue(content);
    if (kind == RuleKind::Overflowing)
    {
        leaves.push(isReachable ? variables[rules.overflowVariable]
                                : function.poison(lil::Type::boolean()));
    }
    rules = outer;
    return leaves;
}

// Indexes and slices

lil::Value FunctionLowering::lowerIndex(Node node, lil::Value count, bool allowsEnd)
{
    const Type type = typeOf(node);
    lil::Value index = lowerScalar(node);
    if (!isReachable)
    {
        return index;
    }
    builder.setLocation(body.location(node));
    const std::uint32_t bits = function.pointerBits();
    const std::uint32_t given = function.type(index).intWidth();
    if (given < bits)
    {
        // A negative index becomes a huge one.
        index = builder.convert(isSigned(type) ? lil::Opcode::SExt : lil::Opcode::ZExt,
                                function.sizeType(), index);
    }
    if (count.isValid() && !rules.dropsBounds)
    {
        if (given > bits)
        {
            count = builder.convert(lil::Opcode::ZExt, function.type(index), count);
        }
        const auto knownIndex = function.constantWord(index);
        const auto knownCount = function.constantWord(count);
        const bool isFine =
            knownIndex && knownCount &&
            (*knownIndex < *knownCount || (allowsEnd && *knownIndex == *knownCount));
        if (!isFine)
        {
            trapUnless(builder.compare(allowsEnd ? lil::IntPredicate::LessEqualU
                                                 : lil::IntPredicate::LessU,
                                       index, count),
                       lil::TrapReason::Bounds);
        }
    }
    return given > bits ? builder.convert(lil::Opcode::Trunc, function.sizeType(), index) : index;
}

Leaves FunctionLowering::lowerSlice(Node node)
{
    const auto children = body.children(node);
    const Type baseType = typeOf(children[0]);
    const Type element = types.element(typeOf(node));
    lil::Value start;
    lil::Value count; // Invalid for a pointer without a length.
    const Leaves base = lowerValue(children[0]);
    start = base[0];
    if (types.kind(baseType) == TypeKind::Slice)
    {
        count = base[1];
    }
    else if (types.kind(types.element(baseType)) == TypeKind::Array &&
             types.element(types.element(baseType)) == element)
    {
        count = word(types.count(types.element(baseType)));
    }
    const bool hasStart = body.kind(children[1]) != NodeKind::Empty;
    const bool hasEnd = body.kind(children[2]) != NodeKind::Empty;
    // Left to right, so the start is known before the end is.
    const lil::Value first = hasStart ? lowerIndex(children[1], {}) : word(0);
    const lil::Value end = hasEnd ? lowerIndex(children[2], count, true) : count;
    if (!isReachable)
    {
        return poison(typeOf(node));
    }
    if (!hasStart)
    {
        return {start, end};
    }
    if (!rules.dropsBounds)
    {
        trapUnless(builder.compare(lil::IntPredicate::LessEqualU, first, end),
                   lil::TrapReason::Bounds);
    }
    return {builder.pointerAdd(start, first, shapeOf(element).size), builder.subtract(end, first)};
}

// Conversions

Leaves FunctionLowering::lowerConvert(Node node)
{
    const NodeData& item = body.data(node);
    const Node operand = body.child(node, 0);
    const Type from = typeOf(operand);
    const lil::Type target = owner.shapes.scalar(item.type);
    const auto conversion = item.detailAs<Conversion>();
    if (conversion == Conversion::ErrorToResult)
    {
        Leaves leaves = poison(item.type);
        leaves[0] = lowerScalar(operand);
        return leaves;
    }
    if (shapeOf(from).isMemory)
    {
        lowerToMemory(operand);
        return poison(item.type);
    }
    const Leaves value = lowerValue(operand);
    if (!isReachable)
    {
        return poison(item.type);
    }
    builder.setLocation(item.location);
    switch (conversion)
    {
    case Conversion::As:
        return {lowerCast(from, item.type, value[0])};
    case Conversion::Truncate:
        return {function.type(value[0]) == target
                    ? value[0]
                    : builder.convert(lil::Opcode::Trunc, target, value[0])};
    case Conversion::Bitcast:
        return {function.type(value[0]) == target
                    ? value[0]
                    : builder.convert(lil::Opcode::Bitcast, target, value[0])};
    case Conversion::ToAddress:
        return {builder.convert(lil::Opcode::PtrExpose, target, value[0])};
    case Conversion::FromAddress:
        if (!types.pointerOptions(item.type).isNullable && rules.arithmetic != RuleKind::NoWrap)
        {
            trapUnless(builder.compare(lil::IntPredicate::NotEqual, value[0], word(0)),
                       lil::TrapReason::Null);
        }
        return {builder.convert(lil::Opcode::PtrFromInt, target, value[0])};
    case Conversion::ArrayToSlice:
        return {value[0], word(types.count(types.element(from)))};
    case Conversion::ValueToResult:
    {
        Leaves leaves = {function.intConstant(lil::Type::integer(ErrorCodeBits), 0)};
        leaves.append(value);
        return leaves;
    }
    default:
        return value;
    }
}

lil::Value FunctionLowering::lowerCast(Type from, Type to, lil::Value value)
{
    const TypeKind source = types.kind(from);
    const TypeKind target = types.kind(to);
    const lil::Type wanted = owner.shapes.scalar(to);
    const bool drops = rules.arithmetic == RuleKind::NoWrap;
    if (source == TypeKind::Enum)
    {
        return lowerCast(types.element(from), to, value);
    }
    if (target == TypeKind::Enum)
    {
        return castToEnum(to, castInteger(from, types.element(to), value));
    }
    if (source == TypeKind::Bool)
    {
        return function.type(value) == wanted ? value
                                              : builder.convert(lil::Opcode::ZExt, wanted, value);
    }
    if (source == TypeKind::Pointer)
    {
        if (!drops)
        {
            trapUnless(builder.compare(lil::IntPredicate::NotEqual, value,
                                       function.nullPointer(function.type(value))),
                       lil::TrapReason::Null);
        }
        return value;
    }
    if (source == TypeKind::Float)
    {
        if (target == TypeKind::Float)
        {
            return builder.convert(lil::Opcode::FConvert, wanted, value);
        }
        const SignedPair opcode = drops
                                      ? SignedPair{lil::Opcode::FToIS, lil::Opcode::FToIU}
                                      : SignedPair{lil::Opcode::FToITrapS, lil::Opcode::FToITrapU};
        return builder.convert(opcode.choose(isSigned(to)), wanted, value,
                               drops ? lil::Flags(lil::Flag::InRange) : lil::Flags());
    }
    if (target == TypeKind::Float)
    {
        return builder.convert(isSigned(from) ? lil::Opcode::IToFS : lil::Opcode::IToFU, wanted,
                               value);
    }
    return castInteger(from, to, value);
}

// Traps unless the number stays the same.
lil::Value FunctionLowering::castInteger(Type from, Type to, lil::Value value)
{
    using enum lil::IntPredicate;
    const lil::Type given = function.type(value);
    const lil::Type wanted = owner.shapes.scalar(to);
    const bool fromSigned = isSigned(from);
    const bool toSigned = isSigned(to);
    const std::uint32_t source = given.intWidth();
    const std::uint32_t target = wanted.intWidth();
    const bool drops = rules.arithmetic == RuleKind::NoWrap;
    const auto resize = [&]
    {
        return source == target ? value
                                : builder.convert(source > target ? lil::Opcode::Trunc
                                                  : fromSigned    ? lil::Opcode::SExt
                                                                  : lil::Opcode::ZExt,
                                                  wanted, value);
    };
    const bool alwaysFits =
        fromSigned == toSigned ? target >= source : !fromSigned && target > source;
    if (alwaysFits || drops)
    {
        return resize();
    }
    if (fromSigned && toSigned)
    {
        const lil::Value result = resize();
        const lil::Value back = builder.convert(lil::Opcode::SExt, given, result);
        trapUnless(builder.compare(Equal, back, value), lil::TrapReason::Conversion);
        return result;
    }
    if (fromSigned && target >= source)
    {
        trapUnless(builder.compare(GreaterEqualS, value, function.intConstant(given, 0)),
                   lil::TrapReason::Conversion);
        return resize();
    }
    // Read as unsigned, negative numbers are above every limit.
    const WideInt limit = WideInt::largest(target, to.isValid() && toSigned ? Signedness::Signed
                                                                            : Signedness::Unsigned)
                              .resize(source, Signedness::Unsigned);
    trapUnless(builder.compare(LessEqualU, value, function.intConstant(given, limit)),
               lil::TrapReason::Conversion);
    return resize();
}

lil::Value FunctionLowering::castToEnum(Type to, lil::Value value)
{
    if (rules.arithmetic == RuleKind::NoWrap || !isReachable)
    {
        return value;
    }
    const auto enumerators = types.enumerators(to);
    const Signedness signedness = types.signedness(types.element(to));
    std::vector<WideInt> numbers;
    for (const Enumerator& item : enumerators)
    {
        numbers.push_back(item.value);
    }
    std::ranges::sort(numbers, [&](const WideInt& left, const WideInt& right)
    { return left.compare(right, signedness) < 0; });
    const auto [last, end] = std::ranges::unique(numbers);
    numbers.erase(last, end);
    const lil::Type type = function.type(value);
    const WideInt distance = numbers.back() - numbers.front();
    if (distance.toUnsigned() == numbers.size() - 1)
    {
        const lil::Value moved =
            builder.subtract(value, function.intConstant(type, numbers.front()));
        trapUnless(builder.compare(lil::IntPredicate::LessEqualU, moved,
                                   function.intConstant(type, distance)),
                   lil::TrapReason::Conversion);
        return value;
    }
    const lil::Block selector = builder.block();
    const lil::Block next = function.addBlock();
    const lil::Block bad = function.addBlock();
    SmallVector<lil::TargetOperands, 16> targets;
    targets.push({.block = bad});
    for (const WideInt& number : numbers)
    {
        targets.push({.block = next, .caseValue = function.intConstant(type, number)});
    }
    builder.setBlock(selector);
    builder.switchOn(value, targets);
    builder.setBlock(bad);
    builder.trap(lil::TrapReason::Conversion);
    builder.setBlock(next);
    return value;
}

// Errors

lil::Value FunctionLowering::lowerErrorCode(Node node, Leaves& value, Place& memory)
{
    const Type type = typeOf(node);
    if (shapeOf(type).isMemory)
    {
        memory = lowerToMemory(node);
        return isReachable ? builder.load(lil::Type::integer(ErrorCodeBits), memory.address)
                           : function.poison(lil::Type::integer(ErrorCodeBits));
    }
    const Leaves all = lowerValue(node);
    for (std::size_t leaf = 1; leaf < all.size(); ++leaf)
    {
        value.push(all[leaf]);
    }
    return all[0];
}

Leaves FunctionLowering::lowerTry(Node node)
{
    const Node result = body.child(node, 0);
    const Type type = typeOf(node);
    Leaves value;
    Place memory;
    const lil::Value code = lowerErrorCode(result, value, memory);
    if (!isReachable)
    {
        return poison(type);
    }
    Join good = makeJoin();
    Join bad = makeJoin();
    branchTo(builder.compare(lil::IntPredicate::Equal, code,
                             function.intConstant(function.type(code), 0)),
             good, bad);
    bind(bad);
    const Rules outer = std::exchange(rules, {});
    returnError(code);
    rules = outer;
    bind(good);
    if (shapeOf(typeOf(result)).isMemory && !shapeOf(type).isMemory)
    {
        return loadPlace(partPlace(memory, typeOf(result), 1), type);
    }
    return value;
}

Leaves FunctionLowering::lowerCatch(Node node)
{
    const auto children = body.children(node);
    const Type type = typeOf(node);
    const std::size_t count = shapeOf(type).leaves.size();
    const std::uint32_t first = addVariables(count);
    const auto store = [&](const Leaves& leaves)
    {
        for (std::size_t leaf = 0; leaf < count; ++leaf)
        {
            setVariable(static_cast<std::uint32_t>(first + leaf), leaves[leaf]);
        }
    };
    Leaves value;
    Place memory;
    const lil::Value code = lowerErrorCode(children[0], value, memory);
    if (!isReachable)
    {
        return poison(type);
    }
    Join good = makeJoin();
    Join bad = makeJoin();
    Join end = makeJoin();
    branchTo(builder.compare(lil::IntPredicate::Equal, code,
                             function.intConstant(function.type(code), 0)),
             good, bad);
    bind(good);
    if (shapeOf(typeOf(children[0])).isMemory)
    {
        value = loadPlace(partPlace(memory, typeOf(children[0]), 1), type);
    }
    store(value);
    jumpTo(end);
    bind(bad);
    if (children.size() == 3)
    {
        const Local local = body.local(children[2]);
        declareLocal(local);
        setLocal(local, {code});
    }
    store(lowerValue(children[1]));
    jumpTo(end);
    bind(end);
    return loadPlace({.kind = Place::Kind::Variables, .firstVariable = first}, type);
}

// Built-in operations

Leaves FunctionLowering::lowerBuiltin(Node node)
{
    using enum BuiltinKind;
    using lil::Opcode;
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    const auto kind = item.detailAs<BuiltinKind>();
    if (kind >= AtomicLoad && kind <= AtomicCompareExchange)
    {
        return lowerAtomic(node);
    }
    SmallVector<lil::Value, 4> values;
    for (const Node child : children)
    {
        values.push(lowerScalar(child));
    }
    if (!isReachable)
    {
        return poison(item.type);
    }
    builder.setLocation(item.location);
    const bool isFloat = !values.empty() && function.type(values[0]).holdsFloats();
    const bool hasSign = !children.empty() && isSigned(typeOf(children[0]));
    const auto round = [&](RoundingMode mode) -> Leaves
    { return {builder.unary(Opcode::FRound, values[0], {}, static_cast<std::uint8_t>(mode))}; };
    switch (kind)
    {
    case Min:
        return {builder.binary(isFloat   ? Opcode::FMinNum
                               : hasSign ? Opcode::MinS
                                         : Opcode::MinU,
                               values[0], values[1])};
    case Max:
        return {builder.binary(isFloat   ? Opcode::FMaxNum
                               : hasSign ? Opcode::MaxS
                                         : Opcode::MaxU,
                               values[0], values[1])};
    case Abs:
        return {builder.unary(isFloat ? Opcode::FAbs : Opcode::Abs, values[0])};
    case PopCount:
        return {builder.unary(Opcode::PopCount, values[0])};
    case LeadingZeros:
        return {builder.unary(Opcode::Clz, values[0])};
    case TrailingZeros:
        return {builder.unary(Opcode::Ctz, values[0])};
    case ByteSwap:
        // A single byte has nothing to swap.
        return {function.type(values[0]).intWidth() == 8
                    ? values[0]
                    : builder.unary(Opcode::ByteSwap, values[0])};
    case BitReverse:
        return {builder.unary(Opcode::BitReverse, values[0])};
    case RotateLeft:
    case RotateRight:
    {
        // Rotating by a negative amount works too, because the width divides 2^n.
        const lil::Value amount =
            lowerShiftAmount(typeOf(children[0]), typeOf(children[1]), values[1]);
        return {
            builder.binary(kind == RotateLeft ? Opcode::RotL : Opcode::RotR, values[0], amount)};
    }
    case MultiplyHigh:
        return {
            builder.binaryPair(hasSign ? Opcode::MulWideS : Opcode::MulWideU, values[0], values[1])
                .second};
    case AddCarry:
    case SubtractBorrow:
    {
        const auto [value, carry] =
            builder.chain(kind == AddCarry ? Opcode::AddCarry : Opcode::SubBorrow, values[0],
                          values[1], values[2]);
        return {value, carry};
    }
    case Sqrt:
        return {builder.unary(Opcode::FSqrt, values[0])};
    case Fma:
        return {builder.ternary(Opcode::Fma, values[0], values[1], values[2])};
    case CopySign:
        return {builder.binary(Opcode::FCopySign, values[0], values[1])};
    case Floor:
        return round(RoundingMode::Down);
    case Ceil:
        return round(RoundingMode::Up);
    case TruncateFraction:
        return round(RoundingMode::TowardZero);
    case Round:
        return round(RoundingMode::NearestEven);
    case IsNan:
        return {builder.compare(lil::FloatPredicate::Unordered, values[0], values[0])};
    case MemoryCopy:
    case MemoryMove:
    case MemoryFill:
        builder.memory(kind == MemoryCopy   ? Opcode::MemCopy
                       : kind == MemoryMove ? Opcode::MemMove
                                            : Opcode::MemFill,
                       values[0], values[1], values[2]);
        return {};
    case VolatileLoad:
    case VolatileStore:
    {
        const Type pointer = typeOf(children[0]);
        const std::uint32_t alignment = types.pointerOptions(pointer).alignment;
        if (kind == VolatileLoad)
        {
            return {builder.load(owner.shapes.scalar(item.type), values[0], alignment,
                                 lil::Flag::Volatile)};
        }
        builder.store(values[1], values[0], alignment, lil::Flag::Volatile);
        return {};
    }
    case Fence:
        builder.fence(builtinOrder(item));
        return {};
    case Prefetch:
        builder.pointerEffect(Opcode::Prefetch, values[0]);
        return {};
    case Assume:
        builder.assume(values[0]);
        return {};
    case Unreachable:
        builder.unreachable();
        setUnreachable();
        return {};
    case Trap:
        builder.trap();
        setUnreachable();
        return {};
    case StackAllocate:
        return {builder.stackAllocate(values[0])};
    default:
        std::unreachable();
    }
}

Leaves FunctionLowering::lowerAtomic(Node node)
{
    using enum BuiltinKind;
    const NodeData& item = body.data(node);
    const auto children = body.children(node);
    const auto kind = item.detailAs<BuiltinKind>();
    const Type target = types.element(typeOf(children[0]));
    const lil::Type type = owner.shapes.scalar(target);
    // A `bool` takes a byte in memory.
    const lil::Type stored = type.isBool() ? lil::Type::integer(8) : type;
    SmallVector<lil::Value, 4> values;
    for (const Node child : children)
    {
        lil::Value value = lowerScalar(child);
        if (stored != type && !values.empty())
        {
            value = builder.convert(lil::Opcode::ZExt, stored, value);
        }
        values.push(value);
    }
    if (!isReachable)
    {
        return poison(item.type);
    }
    builder.setLocation(item.location);
    const lil::Ordering order = builtinOrder(item);
    const auto result = [&](lil::Value value)
    { return stored == type ? value : builder.convert(lil::Opcode::Trunc, type, value); };
    const bool hasSign = isSigned(target);
    lil::CombineKind combine = lil::CombineKind::Exchange;
    switch (kind)
    {
    case AtomicLoad:
        return {result(builder.atomicLoad(stored, values[0], order))};
    case AtomicStore:
        builder.atomicStore(values[1], values[0], order);
        return {};
    case AtomicCompareExchange:
    {
        const auto [old, wrote] =
            builder.compareExchange(values[0], values[1], values[2], order, builtinOrder(item, 1));
        return {result(old), wrote};
    }
    case AtomicAdd:
        combine = lil::CombineKind::Add;
        break;
    case AtomicSub:
        combine = lil::CombineKind::Sub;
        break;
    case AtomicAnd:
        combine = lil::CombineKind::And;
        break;
    case AtomicOr:
        combine = lil::CombineKind::Or;
        break;
    case AtomicXor:
        combine = lil::CombineKind::Xor;
        break;
    case AtomicMin:
        combine = hasSign ? lil::CombineKind::MinS : lil::CombineKind::MinU;
        break;
    case AtomicMax:
        combine = hasSign ? lil::CombineKind::MaxS : lil::CombineKind::MaxU;
        break;
    default:
        break;
    }
    return {result(builder.atomicUpdate(combine, values[0], values[1], order))};
}

} // namespace blitz::hil
