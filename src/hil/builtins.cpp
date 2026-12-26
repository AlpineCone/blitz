#include "blitz/hil/builtins.hpp"

#include "blitz/hil/nodeBuilder.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace blitz::hil
{

namespace
{

constexpr std::size_t KindCount = static_cast<std::size_t>(BuiltinKind::StackAllocate) + 1;

constexpr std::array<BuiltinInfo, KindCount> Builtins = {{
    {"min", 2},
    {"max", 2},
    {"abs", 1},
    {"popCount", 1},
    {"leadingZeros", 1},
    {"trailingZeros", 1},
    {"byteSwap", 1},
    {"bitReverse", 1},
    {"rotateLeft", 2},
    {"rotateRight", 2},
    {"multiplyHigh", 2},
    {"addCarry", 3},
    {"subtractBorrow", 3},
    {"sqrt", 1},
    {"fma", 3},
    {"copySign", 2},
    {"floor", 1},
    {"ceil", 1},
    {"truncateFraction", 1},
    {"round", 1},
    {"isNan", 1},
    {"memoryCopy", 3},
    {"memoryMove", 3},
    {"memoryFill", 3},
    {"volatileLoad", 1},
    {"volatileStore", 2},
    {"atomicLoad", 1, 1},
    {"atomicStore", 2, 1},
    {"atomicAdd", 2, 1},
    {"atomicSub", 2, 1},
    {"atomicAnd", 2, 1},
    {"atomicOr", 2, 1},
    {"atomicXor", 2, 1},
    {"atomicMin", 2, 1},
    {"atomicMax", 2, 1},
    {"atomicExchange", 2, 1},
    {"atomicCompareExchange", 3, 2},
    {"fence", 0, 1},
    {"prefetch", 1},
    {"assume", 1},
    {"unreachable", 0},
    {"trap", 0},
    {"stackAllocate", 1},
}};

constexpr std::array<std::string_view, 5> Orderings = {"relaxed", "acquire", "release",
                                                       "acquireRelease", "sequential"};

} // namespace

const BuiltinInfo& builtinInfo(BuiltinKind kind)
{
    return Builtins[static_cast<std::size_t>(kind)];
}

std::optional<BuiltinKind> builtinFromName(std::string_view name)
{
    const auto found = std::ranges::find(Builtins, name, &BuiltinInfo::name);
    return found != Builtins.end()
               ? std::optional(static_cast<BuiltinKind>(found - Builtins.begin()))
               : std::nullopt;
}

std::string_view orderingName(lil::Ordering ordering)
{
    return Orderings[static_cast<std::size_t>(ordering)];
}

std::optional<lil::Ordering> orderingFromName(std::string_view name)
{
    const auto found = std::ranges::find(Orderings, name);
    return found != Orderings.end()
               ? std::optional(static_cast<lil::Ordering>(found - Orderings.begin()))
               : std::nullopt;
}

Node NodeBuilder::finishBuiltin(BuiltinKind kind, Type type, std::span<const Node> operands,
                                std::uint64_t number)
{
    for (const Node operand : operands)
    {
        if (isInvalid(operand))
        {
            return operand;
        }
    }
    return addList(NodeKind::Builtin, type, operands, number, static_cast<std::uint8_t>(kind));
}

Node NodeBuilder::builtin(BuiltinKind kind, std::span<const Node> given,
                          std::span<const lil::Ordering> orders)
{
    using enum BuiltinKind;
    const BuiltinInfo& info = builtinInfo(kind);
    for (const Node operand : given)
    {
        if (isInvalid(operand))
        {
            return operand;
        }
    }
    if (given.size() != info.operandCount || orders.size() != info.orderCount)
    {
        return error(std::format("`@{}` takes {} value{}{}", info.name, info.operandCount,
                                 info.operandCount == 1 ? "" : "s",
                                 info.orderCount == 0   ? ""
                                 : info.orderCount == 1 ? " and a memory order"
                                                        : " and two memory orders"));
    }
    SmallVector<Node, 4> operands(given);
    const Type usize = types.pointerInt(Signedness::Unsigned);
    const Type voidType = types.voidType();
    const Type byte = types.intType(8, Signedness::Unsigned);
    // Checks that the type fits the operation, and says what does if not.
    const auto needs = [&](bool isAllowed, std::string_view wanted)
    {
        if (!isAllowed)
        {
            error(std::format("`@{}` works with {}", info.name, wanted));
        }
        return isAllowed;
    };
    const auto isInteger = [&](Node node) { return types.isInteger(typeOf(node)); };
    const auto isFloat = [&](Node node) { return typeKind(node) == TypeKind::Float; };
    const auto isPointer = [&](Node node)
    {
        return typeKind(node) == TypeKind::Pointer &&
               !types.pointerOptions(typeOf(node)).isNullable;
    };
    const auto invalid = [&] { return add(NodeKind::Invalid, {}); };

    switch (kind)
    {
    case Min:
    case Max:
    case MultiplyHigh:
    case CopySign:
    {
        if (!unify(operands[0], operands[1]))
        {
            return invalid();
        }
        operands[0] = settle(operands[0]);
        if (isInvalid(operands[0]))
        {
            return invalid();
        }
        const bool takesIntegers = kind != CopySign;
        const bool takesFloats = kind != MultiplyHigh;
        const std::string_view wanted = !takesIntegers ? "floats"
                                        : takesFloats  ? "integers and floats"
                                                       : "integers";
        return needs((takesIntegers && isInteger(operands[0])) ||
                         (takesFloats && isFloat(operands[0])),
                     wanted)
                   ? finishBuiltin(kind, typeOf(operands[0]), operands)
                   : invalid();
    }
    case Abs:
    case PopCount:
    case LeadingZeros:
    case TrailingZeros:
    case ByteSwap:
    case BitReverse:
    case Sqrt:
    case Floor:
    case Ceil:
    case TruncateFraction:
    case Round:
    case IsNan:
    {
        operands[0] = settle(operands[0]);
        if (isInvalid(operands[0]))
        {
            return invalid();
        }
        const Type type = typeOf(operands[0]);
        const bool takesFloats = kind == Abs || kind >= Sqrt;
        const bool takesIntegers = kind < Sqrt;
        const std::string_view wanted = !takesIntegers ? "floats"
                                        : takesFloats  ? "signed integers and floats"
                                                       : "integers";
        bool isAllowed =
            (takesIntegers && isInteger(operands[0])) || (takesFloats && isFloat(operands[0]));
        isAllowed &= kind != Abs || isFloat(operands[0]) ||
                     (isInteger(operands[0]) && types.signedness(type) == Signedness::Signed);
        if (!needs(isAllowed, wanted))
        {
            return invalid();
        }
        if (kind == ByteSwap && bitsOf(type) % 8 != 0)
        {
            return error(std::format("`{}` does not consist of full bytes", nameOf(type)));
        }
        return finishBuiltin(kind, kind == IsNan ? types.boolType() : type, operands);
    }
    case RotateLeft:
    case RotateRight:
        operands[0] = settle(operands[0]);
        if (isInvalid(operands[0]) || !needs(isInteger(operands[0]), "integers"))
        {
            return invalid();
        }
        if (isUntyped(operands[1]))
        {
            operands[1] = coerce(operands[1], types.intType(32, Signedness::Unsigned));
        }
        else if (!isInteger(operands[1]))
        {
            return errorAt(operands[1], "the amount of a rotation must be an integer");
        }
        return finishBuiltin(kind, typeOf(operands[0]), operands);
    case AddCarry:
    case SubtractBorrow:
    {
        if (!unify(operands[0], operands[1]))
        {
            return invalid();
        }
        operands[0] = settle(operands[0]);
        operands[2] = condition(operands[2]);
        if (anyInvalid({operands[0], operands[2]}) || !needs(isInteger(operands[0]), "integers"))
        {
            return invalid();
        }
        const Type members[] = {typeOf(operands[0]), types.boolType()};
        return finishBuiltin(kind, types.tuple(members), operands);
    }
    case Fma:
        if (!unify(operands[0], operands[1]) || !unify(operands[0], operands[2]))
        {
            return invalid();
        }
        operands[0] = settle(operands[0]);
        if (isInvalid(operands[0]) || !needs(isFloat(operands[0]), "floats"))
        {
            return invalid();
        }
        operands[1] = coerce(operands[1], typeOf(operands[0]));
        return finishBuiltin(kind, typeOf(operands[0]), operands);
    case MemoryCopy:
    case MemoryMove:
    case MemoryFill:
    {
        const std::size_t pointers = kind == MemoryFill ? 1 : 2;
        for (std::size_t index = 0; index < pointers; ++index)
        {
            operands[index] = settle(operands[index]);
            if (isInvalid(operands[index]))
            {
                return invalid();
            }
            if (typeKind(operands[index]) != TypeKind::Pointer ||
                (index == 0 && types.pointerOptions(typeOf(operands[index])).isConst))
            {
                return errorAt(operands[index], std::format("`@{}` needs a pointer{}", info.name,
                                                            index == 0 ? " that can write" : ""));
            }
        }
        if (kind == MemoryFill)
        {
            operands[1] = coerce(operands[1], byte);
        }
        operands[2] = coerce(operands[2], usize);
        return finishBuiltin(kind, voidType, operands);
    }
    case VolatileLoad:
    case VolatileStore:
    {
        operands[0] = settle(operands[0]);
        if (isInvalid(operands[0]) || !needs(isPointer(operands[0]), "pointers"))
        {
            return invalid();
        }
        const Type target = types.element(typeOf(operands[0]));
        const TypeKind targetKind = types.kind(target);
        const bool isScalar = types.isInteger(target) || targetKind == TypeKind::Float ||
                              targetKind == TypeKind::Bool || targetKind == TypeKind::Enum ||
                              targetKind == TypeKind::Pointer || targetKind == TypeKind::Function;
        if (!needs(isScalar, "pointers to single values"))
        {
            return invalid();
        }
        if (kind == VolatileStore)
        {
            if (types.pointerOptions(typeOf(operands[0])).isConst)
            {
                return errorAt(operands[0], "this pointer cannot write");
            }
            operands[1] = coerce(operands[1], target);
        }
        return finishBuiltin(kind, kind == VolatileLoad ? target : voidType, operands);
    }
    case Fence:
        if (orders[0] == lil::Ordering::Relaxed)
        {
            return error("a relaxed fence does nothing");
        }
        return finishBuiltin(kind, voidType, {}, static_cast<std::uint64_t>(orders[0]));
    case Prefetch:
        operands[0] = settle(operands[0]);
        return !isInvalid(operands[0]) &&
                       needs(typeKind(operands[0]) == TypeKind::Pointer, "pointers")
                   ? finishBuiltin(kind, voidType, operands)
                   : invalid();
    case Assume:
        operands[0] = condition(operands[0]);
        return finishBuiltin(kind, voidType, operands);
    case Unreachable:
    case Trap:
        return finishBuiltin(kind, types.neverType(), {});
    case StackAllocate:
        operands[0] = coerce(operands[0], usize);
        return finishBuiltin(kind, types.pointer(byte, {.alignment = 16}), operands);
    default:
        return atomic(kind, operands, orders);
    }
}

Node NodeBuilder::atomic(BuiltinKind kind, std::span<const Node> given,
                         std::span<const lil::Ordering> orders)
{
    using enum lil::Ordering;
    SmallVector<Node, 4> operands(given);
    operands[0] = settle(operands[0]);
    if (isInvalid(operands[0]))
    {
        return operands[0];
    }
    const std::string_view name = builtinInfo(kind).name;
    if (typeKind(operands[0]) != TypeKind::Pointer ||
        types.pointerOptions(typeOf(operands[0])).isNullable)
    {
        return errorAt(operands[0], std::format("`@{}` needs a pointer", name));
    }
    const Type target = types.element(typeOf(operands[0]));
    const TypeKind targetKind = types.kind(target);
    const bool isInteger = types.isInteger(target);
    const bool isWord = isInteger || targetKind == TypeKind::Pointer ||
                        targetKind == TypeKind::Enum || targetKind == TypeKind::Bool;
    const bool isArithmetic = kind >= BuiltinKind::AtomicAdd && kind <= BuiltinKind::AtomicMax;
    if (isArithmetic ? !isInteger : !isWord)
    {
        return errorAt(operands[0],
                       std::format("`@{}` does not work with `{}`", name, nameOf(target)));
    }
    const auto layout = module.typeLayouts.layout(target);
    if (isInteger && (bitsOf(target) != layout->size * 8 || layout->size > 16 ||
                      (layout->size & (layout->size - 1)) != 0))
    {
        return errorAt(operands[0],
                       std::format("the width of `{}` has no atomic operations", nameOf(target)));
    }
    const std::uint32_t alignment = types.pointerOptions(typeOf(operands[0])).alignment;
    if (alignment != 0 && alignment < layout->size)
    {
        return errorAt(operands[0], "atomic operations need memory with its natural alignment");
    }
    if (kind != BuiltinKind::AtomicLoad && types.pointerOptions(typeOf(operands[0])).isConst)
    {
        return errorAt(operands[0], "this pointer cannot write");
    }
    const bool isLoadOrder = orders[0] != Release && orders[0] != AcquireRelease;
    const bool isStoreOrder = orders[0] != Acquire && orders[0] != AcquireRelease;
    const bool isWrongOrder = (kind == BuiltinKind::AtomicLoad && !isLoadOrder) ||
                              (kind == BuiltinKind::AtomicStore && !isStoreOrder) ||
                              (kind == BuiltinKind::AtomicCompareExchange &&
                               (orders[1] == Release || orders[1] == AcquireRelease));
    if (isWrongOrder)
    {
        return error(std::format("`@{}` cannot have this memory order", name));
    }
    for (std::size_t index = 1; index < operands.size(); ++index)
    {
        operands[index] = coerce(operands[index], target);
    }
    Type result = target;
    if (kind == BuiltinKind::AtomicStore)
    {
        result = types.voidType();
    }
    else if (kind == BuiltinKind::AtomicCompareExchange)
    {
        const Type members[] = {target, types.boolType()};
        result = types.tuple(members);
    }
    const std::uint64_t second = orders.size() == 2 ? static_cast<std::uint64_t>(orders[1]) : 0;
    return finishBuiltin(kind, result, operands,
                         static_cast<std::uint64_t>(orders[0]) | second << 8);
}

} // namespace blitz::hil
