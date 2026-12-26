#include "blitz/lil/evaluate.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <format>
#include <optional>
#include <utility>

namespace blitz::lil
{
namespace
{

constexpr auto Signed = Signedness::Signed;
constexpr auto Unsigned = Signedness::Unsigned;

// The result of an operation on one lane.
struct LaneResult
{
    std::array<Scalar, 2> values;
    Evaluation evaluation = {};
};

LaneResult give(WideInt bits)
{
    return {.values = {Scalar{.bits = std::move(bits)}, Scalar{}}};
}

LaneResult give(const FloatValue& value)
{
    return give(value.toBits());
}

LaneResult give(bool value)
{
    return give(WideInt(1, value ? 1 : 0));
}

LaneResult give(WideInt first, WideInt second)
{
    return {.values = {Scalar{.bits = std::move(first)}, Scalar{.bits = std::move(second)}}};
}

// The value, or poison when a promise was broken.
LaneResult giveIf(bool isKept, WideInt bits)
{
    const std::uint32_t width = bits.width();
    return isKept ? give(std::move(bits)) : LaneResult{.values = {Scalar::poison(width), Scalar{}}};
}

LaneResult trap(TrapReason reason)
{
    return {.values = {}, .evaluation = {.status = EvaluationStatus::Trapped, .reason = reason}};
}

LaneResult undefined(std::string_view message)
{
    return {.values = {},
            .evaluation = {.status = EvaluationStatus::Undefined, .message = message}};
}

LaneResult giveOrTrap(const WideInt::Overflowing& result)
{
    return result.overflowed ? trap(TrapReason::Overflow) : give(result.value);
}

LaneResult giveBoth(const WideInt::Overflowing& result)
{
    return give(result.value, WideInt(1, result.overflowed ? 1 : 0));
}

bool holds(IntPredicate predicate, const WideInt& left, const WideInt& right)
{
    using enum IntPredicate;
    switch (predicate)
    {
    case Equal:
        return left == right;
    case NotEqual:
        return left != right;
    case LessS:
        return left.compare(right, Signed) < 0;
    case LessEqualS:
        return left.compare(right, Signed) <= 0;
    case GreaterS:
        return left.compare(right, Signed) > 0;
    case GreaterEqualS:
        return left.compare(right, Signed) >= 0;
    case LessU:
        return left.compare(right, Unsigned) < 0;
    case LessEqualU:
        return left.compare(right, Unsigned) <= 0;
    case GreaterU:
        return left.compare(right, Unsigned) > 0;
    case GreaterEqualU:
        return left.compare(right, Unsigned) >= 0;
    }
    return false;
}

bool holds(FloatPredicate predicate, const FloatValue& left, const FloatValue& right)
{
    using enum FloatPredicate;
    const std::partial_ordering order = left.compare(right);
    const bool isUnordered = order == std::partial_ordering::unordered;
    switch (predicate)
    {
    case OrderedEqual:
        return order == 0;
    case OrderedNotEqual:
        return order < 0 || order > 0;
    case OrderedLess:
        return order < 0;
    case OrderedLessEqual:
        return order <= 0;
    case OrderedGreater:
        return order > 0;
    case OrderedGreaterEqual:
        return order >= 0;
    case UnorderedEqual:
        return isUnordered || order == 0;
    case UnorderedNotEqual:
        return order != 0;
    case UnorderedLess:
        return isUnordered || order < 0;
    case UnorderedLessEqual:
        return isUnordered || order <= 0;
    case UnorderedGreater:
        return isUnordered || order > 0;
    case UnorderedGreaterEqual:
        return isUnordered || order >= 0;
    case Ordered:
        return !isUnordered;
    case Unordered:
        return isUnordered;
    }
    return false;
}

FloatClass classOf(const FloatValue& value)
{
    if (value.isNan())
    {
        return value.isSignalingNan() ? FloatClass::SignalingNan : FloatClass::QuietNan;
    }
    const bool isNegative = value.isNegative();
    if (value.isInfinity())
    {
        return isNegative ? FloatClass::NegativeInfinity : FloatClass::PositiveInfinity;
    }
    if (value.isZero())
    {
        return isNegative ? FloatClass::NegativeZero : FloatClass::PositiveZero;
    }
    if (value.isSubnormal())
    {
        return isNegative ? FloatClass::NegativeSubnormal : FloatClass::PositiveSubnormal;
    }
    return isNegative ? FloatClass::NegativeNormal : FloatClass::PositiveNormal;
}

// The amount of a shift, modulo the width.
std::uint32_t shiftAmount(const WideInt& amount)
{
    const std::uint32_t width = amount.width();
    if (const std::optional<std::uint64_t> small = amount.toUnsigned())
    {
        return static_cast<std::uint32_t>(*small % width);
    }
    const WideInt rest = amount.divide(WideInt(width, width), Unsigned).remainder;
    return static_cast<std::uint32_t>(rest.toUnsigned().value_or(0));
}

LaneResult shift(const InstructionInfo& info, const WideInt& value, const WideInt& count)
{
    const std::uint32_t width = value.width();
    const std::uint32_t amount = shiftAmount(count);
    const auto given = count.toUnsigned();
    bool isKept = !info.flags.has(Flag::InRange) || (given && *given < width);
    if (info.opcode == Opcode::Shl)
    {
        WideInt result = value.shiftLeft(amount);
        isKept &=
            !info.flags.has(Flag::NoUnsignedWrap) || result.shiftRight(amount, Unsigned) == value;
        isKept &= !info.flags.has(Flag::NoSignedWrap) || result.shiftRight(amount, Signed) == value;
        return giveIf(isKept, std::move(result));
    }
    WideInt result = value.shiftRight(amount, info.opcode == Opcode::ShrS ? Signed : Unsigned);
    isKept &= !info.flags.has(Flag::Exact) || result.shiftLeft(amount) == value;
    return giveIf(isKept, std::move(result));
}

LaneResult divide(const InstructionInfo& info, const WideInt& left, const WideInt& right)
{
    const bool isSigned = info.opcode == Opcode::DivS || info.opcode == Opcode::RemS;
    const bool isDivision = info.opcode == Opcode::DivS || info.opcode == Opcode::DivU;
    const bool isUnchecked = info.flags.has(Flag::Unchecked);
    if (right.isZero())
    {
        return isUnchecked ? undefined("an `unchecked` division by zero")
                           : trap(TrapReason::DivideByZero);
    }
    if (isDivision && isSigned && right.isAllOnes() &&
        left == WideInt::smallest(left.width(), Signed))
    {
        return isUnchecked ? undefined("the result of an `unchecked` division overflows")
                           : trap(TrapReason::Overflow);
    }
    WideInt::Division result = left.divide(right, isSigned ? Signed : Unsigned);
    return isDivision ? giveIf(!info.flags.has(Flag::Exact) || result.remainder.isZero(),
                               std::move(result.quotient))
                      : give(std::move(result.remainder));
}

// Adds with a carry, or subtracts with a borrow.
LaneResult chain(bool isAddition, const WideInt& left, const WideInt& right, const WideInt& carry)
{
    const WideInt extra = carry.resize(left.width(), Unsigned);
    const WideInt::Overflowing first = isAddition ? left.addOverflowing(right, Unsigned)
                                                  : left.subtractOverflowing(right, Unsigned);
    const WideInt::Overflowing second = isAddition
                                            ? first.value.addOverflowing(extra, Unsigned)
                                            : first.value.subtractOverflowing(extra, Unsigned);
    return giveBoth({.value = second.value, .overflowed = first.overflowed || second.overflowed});
}

LaneResult evaluateInts(const InstructionInfo& info, std::span<const Scalar* const> operands)
{
    using enum Opcode;
    const WideInt& a = operands[0]->bits;
    const WideInt& b = operands.size() > 1 ? operands[1]->bits : a;
    const std::uint32_t width = a.width();
    const bool isUnsignedKept = info.flags.has(Flag::NoUnsignedWrap);
    const bool isSignedKept = info.flags.has(Flag::NoSignedWrap);
    const auto wrap = [&](auto operation)
    {
        WideInt::Overflowing result = operation(Unsigned);
        const bool isKept = (!isUnsignedKept || !result.overflowed) &&
                            (!isSignedKept || !operation(Signed).overflowed);
        return giveIf(isKept, std::move(result.value));
    };
    const auto pick = [&](bool isFirst) { return give(isFirst ? a : b); };
    switch (info.opcode)
    {
    case Add:
        return wrap([&](Signedness sign) { return a.addOverflowing(b, sign); });
    case Sub:
        return wrap([&](Signedness sign) { return a.subtractOverflowing(b, sign); });
    case Mul:
        return wrap([&](Signedness sign) { return a.multiplyOverflowing(b, sign); });
    case AddTrapS:
        return giveOrTrap(a.addOverflowing(b, Signed));
    case AddTrapU:
        return giveOrTrap(a.addOverflowing(b, Unsigned));
    case SubTrapS:
        return giveOrTrap(a.subtractOverflowing(b, Signed));
    case SubTrapU:
        return giveOrTrap(a.subtractOverflowing(b, Unsigned));
    case MulTrapS:
        return giveOrTrap(a.multiplyOverflowing(b, Signed));
    case MulTrapU:
        return giveOrTrap(a.multiplyOverflowing(b, Unsigned));
    case AddSatS:
        return give(a.addSaturating(b, Signed));
    case AddSatU:
        return give(a.addSaturating(b, Unsigned));
    case SubSatS:
        return give(a.subtractSaturating(b, Signed));
    case SubSatU:
        return give(a.subtractSaturating(b, Unsigned));
    case MulSatS:
        return give(a.multiplySaturating(b, Signed));
    case MulSatU:
        return give(a.multiplySaturating(b, Unsigned));
    case AddOverflowS:
        return giveBoth(a.addOverflowing(b, Signed));
    case AddOverflowU:
        return giveBoth(a.addOverflowing(b, Unsigned));
    case SubOverflowS:
        return giveBoth(a.subtractOverflowing(b, Signed));
    case SubOverflowU:
        return giveBoth(a.subtractOverflowing(b, Unsigned));
    case MulOverflowS:
        return giveBoth(a.multiplyOverflowing(b, Signed));
    case MulOverflowU:
        return giveBoth(a.multiplyOverflowing(b, Unsigned));
    case AddCarry:
        return chain(true, a, b, operands[2]->bits);
    case SubBorrow:
        return chain(false, a, b, operands[2]->bits);
    case MulWideS:
        return give(a * b, a.multiplyHigh(b, Signed));
    case MulWideU:
        return give(a * b, a.multiplyHigh(b, Unsigned));
    case DivS:
    case DivU:
    case RemS:
    case RemU:
        return divide(info, a, b);
    case Abs:
        return giveIf(!isSignedKept || a != WideInt::smallest(width, Signed), a.absolute());
    case MinS:
        return pick(a.compare(b, Signed) < 0);
    case MinU:
        return pick(a.compare(b, Unsigned) < 0);
    case MaxS:
        return pick(a.compare(b, Signed) > 0);
    case MaxU:
        return pick(a.compare(b, Unsigned) > 0);
    case And:
        return give(a & b);
    case Or:
        return give(a | b);
    case Xor:
        return give(a ^ b);
    case Shl:
    case ShrS:
    case ShrU:
        return shift(info, a, b);
    case RotL:
        return give(a.rotateLeft(shiftAmount(b)));
    case RotR:
        return give(a.rotateRight(shiftAmount(b)));
    case FunnelL:
    {
        const std::uint32_t amount = shiftAmount(operands[2]->bits);
        return give(amount == 0 ? a : a.shiftLeft(amount) | b.shiftRight(width - amount, Unsigned));
    }
    case FunnelR:
    {
        const std::uint32_t amount = shiftAmount(operands[2]->bits);
        return give(amount == 0 ? b : b.shiftRight(amount, Unsigned) | a.shiftLeft(width - amount));
    }
    // The count of an `i1` can be 1, which still fits. Wider types always have room.
    case PopCount:
        return give(WideInt(width, a.countOnes()));
    case Clz:
        return giveIf(!info.flags.has(Flag::NonZero) || !a.isZero(),
                      WideInt(width, a.countLeadingZeros()));
    case Ctz:
        return giveIf(!info.flags.has(Flag::NonZero) || !a.isZero(),
                      WideInt(width, a.countTrailingZeros()));
    case ByteSwap:
        return give(a.reverseBytes());
    case BitReverse:
        return give(a.reverseBits());
    case Trunc:
    {
        const std::uint32_t target = info.type.intWidth();
        WideInt result = a.truncate(target);
        const bool isKept = (!isUnsignedKept || result.extend(width, Unsigned) == a) &&
                            (!isSignedKept || result.extend(width, Signed) == a);
        return giveIf(isKept, std::move(result));
    }
    case SExt:
        return give(a.extend(info.type.intWidth(), Signed));
    case ZExt:
        return giveIf(!info.flags.has(Flag::NonNegative) || !a.isNegative(),
                      a.extend(info.type.intWidth(), Unsigned));
    case IToFS:
        return give(FloatValue::fromInt(info.type.floatKind(), a, Signed).value);
    case IToFU:
        return give(FloatValue::fromInt(info.type.floatKind(), a, Unsigned).value);
    default:
        break;
    }
    return undefined("the operation cannot be evaluated");
}

std::optional<FloatValue> floatOperation(const InstructionInfo& info, const FloatValue& a,
                                         const FloatValue& b, const FloatValue& c)
{
    using enum Opcode;
    switch (info.opcode)
    {
    case FAdd:
        return a.add(b).value;
    case FSub:
        return a.subtract(b).value;
    case FMul:
        return a.multiply(b).value;
    case FDiv:
        return a.divide(b).value;
    case FRem:
        return a.remainder(b).value;
    case Fma:
        return a.multiplyAdd(b, c).value;
    case FSqrt:
        return a.squareRoot().value;
    case FNeg:
        return a.negated();
    case FAbs:
        return a.absolute();
    case FCopySign:
        return a.withSign(b.isNegative());
    case FRound:
        return a.roundToIntegral(info.detailAs<RoundingMode>()).value;
    case FMin:
        return a.minimum(b).value;
    case FMax:
        return a.maximum(b).value;
    case FMinNum:
        return a.minimumNumber(b).value;
    case FMaxNum:
        return a.maximumNumber(b).value;
    case FConvert:
        return a.convert(info.type.floatKind()).value;
    default:
        return std::nullopt;
    }
}

LaneResult evaluateFloats(const InstructionInfo& info, FloatKind kind,
                          std::span<const Scalar* const> operands)
{
    using enum Opcode;
    const auto operand = [&](std::size_t index)
    { return FloatValue::fromBits(kind, operands[index < operands.size() ? index : 0]->bits); };
    const FloatValue a = operand(0);
    const FloatValue b = operand(1);
    const FloatValue c = operand(2);

    // `nnan` and `ninf` are promises about the operands and the result.
    const auto breaksPromise = [&](const FloatValue& value)
    {
        return (info.flags.has(Flag::NoNan) && value.isNan()) ||
               (info.flags.has(Flag::NoInfinity) && value.isInfinity());
    };
    const bool isKept = !breaksPromise(a) && !breaksPromise(b) && !breaksPromise(c);
    if (const std::optional<FloatValue> result = floatOperation(info, a, b, c))
    {
        return giveIf(isKept && !breaksPromise(*result), result->toBits());
    }
    switch (info.opcode)
    {
    case FCompare:
        return giveIf(isKept, WideInt(1, holds(info.detailAs<FloatPredicate>(), a, b) ? 1 : 0));
    case FClass:
        return give((info.immediate & static_cast<std::uint64_t>(classOf(a))) != 0);
    case FToIS:
    case FToIU:
    case FToITrapS:
    case FToITrapU:
    {
        const bool isSigned = info.opcode == FToIS || info.opcode == FToITrapS;
        const FloatToIntResult result = a.toInt(info.type.intWidth(), isSigned ? Signed : Unsigned);
        if (info.opcode == FToITrapS || info.opcode == FToITrapU)
        {
            return result.flags.invalid ? trap(TrapReason::Conversion) : give(result.value);
        }
        return giveIf(!info.flags.has(Flag::InRange) || !result.flags.invalid, result.value);
    }
    default:
        break;
    }
    return undefined("the operation cannot be evaluated");
}

LaneResult evaluatePointers(const InstructionInfo& info, std::span<const Scalar* const> operands)
{
    const Scalar& first = *operands[0];
    switch (info.opcode)
    {
    case Opcode::PtrAdd:
    {
        const WideInt scale(first.bits.width(), info.immediate);
        return {.values = {
                    Scalar{.bits = first.bits + operands[1]->bits * scale, .origin = first.origin},
                    Scalar{}}};
    }
    case Opcode::PtrFromInt:
        return {.values = {Scalar{.bits = first.bits, .origin = ExposedOrigin}, Scalar{}}};
    default: // `ptr.addr` and `ptr.expose`
        return give(first.bits);
    }
}

// Whether dividing poison by this value is fine: without a check the result is just poison.
bool isHarmlessDivisor(const InstructionInfo& info, const Scalar& divisor)
{
    return info.flags.has(Flag::Unchecked) && !divisor.isPoison && !divisor.bits.isZero() &&
           (info.opcode != Opcode::DivS || !divisor.bits.isAllOnes());
}

// Runs an operation that treats each lane on its own.
Evaluation evaluateLanes(const InstructionInfo& info, std::span<const RuntimeValue* const> operands,
                         std::span<RuntimeValue> results)
{
    const Type source = operands[0]->type;
    const bool mayTrap = operationInfo(info.opcode).has(Trait::MayTrap);
    std::array<const Scalar*, 3> scalars{operands[0]->lanes.data(), operands[0]->lanes.data()};
    const std::span<const Scalar*> list = std::span(scalars).first(operands.size());
    for (std::size_t lane = 0; lane < operands[0]->lanes.size(); ++lane)
    {
        bool hasPoison = false;
        for (std::size_t index = 0; index < operands.size(); ++index)
        {
            list[index] = &operands[index]->lanes[lane];
            hasPoison |= list[index]->isPoison;
        }
        if (hasPoison)
        {
            if (mayTrap && !isHarmlessDivisor(info, *list[1]))
            {
                return {.status = EvaluationStatus::Undefined,
                        .message = "poison decides whether the operation traps"};
            }
            for (RuntimeValue& result : results)
            {
                result.lanes[lane].isPoison = true;
            }
            continue;
        }
        LaneResult result;
        if (info.opcode == Opcode::Compare)
        {
            result = give(holds(info.detailAs<IntPredicate>(), list[0]->bits, list[1]->bits));
        }
        else if (source.holdsFloats())
        {
            result = evaluateFloats(info, source.floatKind(), list);
        }
        else if (source.holdsPointers() || info.type.holdsPointers())
        {
            result = evaluatePointers(info, list);
        }
        else
        {
            result = evaluateInts(info, list);
        }
        if (result.evaluation.status != EvaluationStatus::Done)
        {
            return result.evaluation;
        }
        for (std::size_t index = 0; index < results.size(); ++index)
        {
            results[index].lanes[lane] = std::move(result.values[index]);
        }
    }
    return {};
}

// Cuts the bits of all lanes, joined from the lowest upward, into lanes of another width.
void castBits(const RuntimeValue& source, RuntimeValue& result)
{
    const std::uint64_t from = source.lanes[0].bits.width();
    const std::uint64_t to = result.lanes[0].bits.width();
    for (std::size_t lane = 0; lane < result.lanes.size(); ++lane)
    {
        Scalar& target = result.lanes[lane];
        const std::uint64_t start = lane * to;
        for (std::uint64_t index = start / from; index * from < start + to; ++index)
        {
            const Scalar& piece = source.lanes[index];
            const std::uint64_t pieceStart = index * from;
            const auto width = static_cast<std::uint32_t>(std::max(from, to));
            const WideInt wide = piece.bits.resize(width, Unsigned);
            const WideInt moved =
                pieceStart >= start
                    ? wide.shiftLeft(static_cast<std::uint32_t>(pieceStart - start))
                    : wide.shiftRight(static_cast<std::uint32_t>(start - pieceStart), Unsigned);
            target.bits |= moved.resize(static_cast<std::uint32_t>(to), Unsigned);
            target.isPoison |= piece.isPoison;
        }
    }
}

// The lane that an index operand selects.
std::optional<std::size_t> laneIndex(const RuntimeValue& index, std::size_t laneCount)
{
    const std::optional<std::uint64_t> value = index.scalar().bits.toUnsigned();
    return !index.scalar().isPoison && value && *value < laneCount
               ? std::optional(static_cast<std::size_t>(*value))
               : std::nullopt;
}

void select(std::span<const RuntimeValue* const> operands, RuntimeValue& result)
{
    const RuntimeValue& condition = *operands[0];
    for (std::size_t lane = 0; lane < result.lanes.size(); ++lane)
    {
        const Scalar& choice = condition.lanes[condition.type.isVector() ? lane : 0];
        if (choice.isPoison)
        {
            result.lanes[lane].isPoison = true;
        }
        else
        {
            result.lanes[lane] = operands[choice.bits.isZero() ? 2 : 1]->lanes[lane];
        }
    }
}

} // namespace

std::string RuntimeValue::toString() const
{
    const auto describe = [&](const Scalar& scalar) -> std::string
    {
        if (scalar.isPoison)
        {
            return "poison";
        }
        if (type.holdsFloats())
        {
            return FloatValue::fromBits(type.floatKind(), scalar.bits).toString();
        }
        if (type.holdsPointers())
        {
            return "0x" + scalar.bits.toString(Unsigned, 16);
        }
        return type.intWidth() == 1 ? (scalar.bits.isZero() ? "false" : "true")
                                    : scalar.bits.toString(Signed);
    };
    std::string text = type.toString() + " ";
    if (!type.isVector())
    {
        return text + describe(scalar());
    }
    for (std::size_t lane = 0; lane < lanes.size(); ++lane)
    {
        text += lane == 0 ? "<" : ", ";
        text += describe(lanes[lane]);
    }
    return text + ">";
}

bool canEvaluate(Opcode opcode)
{
    const OperationInfo& info = operationInfo(opcode);
    return opcode != Opcode::Erased && (info.isPure() || info.has(Trait::MayTrap));
}

Scalar combine(CombineKind kind, Type type, const Scalar& left, const Scalar& right)
{
    using enum CombineKind;
    const std::uint32_t width = left.bits.width();
    if (kind == Exchange)
    {
        return right;
    }
    if (left.isPoison || right.isPoison)
    {
        return Scalar::poison(width);
    }
    if (type.holdsFloats())
    {
        const FloatValue a = FloatValue::fromBits(type.floatKind(), left.bits);
        const FloatValue b = FloatValue::fromBits(type.floatKind(), right.bits);
        const FloatValue result = kind == FAdd      ? a.add(b).value
                                  : kind == FSub    ? a.subtract(b).value
                                  : kind == FMul    ? a.multiply(b).value
                                  : kind == FMin    ? a.minimum(b).value
                                  : kind == FMax    ? a.maximum(b).value
                                  : kind == FMinNum ? a.minimumNumber(b).value
                                                    : a.maximumNumber(b).value;
        return {.bits = result.toBits()};
    }
    const WideInt& a = left.bits;
    const WideInt& b = right.bits;
    switch (kind)
    {
    case Add:
        return {.bits = a + b};
    case Sub:
        return {.bits = a - b};
    case Mul:
        return {.bits = a * b};
    case And:
        return {.bits = a & b};
    case Nand:
        return {.bits = ~(a & b)};
    case Or:
        return {.bits = a | b};
    case Xor:
        return {.bits = a ^ b};
    case MinS:
        return {.bits = a.compare(b, Signed) < 0 ? a : b};
    case MinU:
        return {.bits = a.compare(b, Unsigned) < 0 ? a : b};
    case MaxS:
        return {.bits = a.compare(b, Signed) > 0 ? a : b};
    case MaxU:
        return {.bits = a.compare(b, Unsigned) > 0 ? a : b};
    default:
        return Scalar::poison(width);
    }
}

Evaluation evaluate(const Function& function, Instruction instruction,
                    std::span<const RuntimeValue* const> operands, std::uint32_t vectorScale,
                    SmallVector<RuntimeValue, 2>& results)
{
    check(canEvaluate(function.opcode(instruction)), "the operation needs an interpreter");
    const InstructionInfo& info = function.info(instruction);
    results.clear();
    for (const Value value : function.results(instruction))
    {
        const Type type = function.type(value);
        RuntimeValue& result = results.emplace();
        result.type = type;
        const std::size_t lanes =
            std::size_t{type.laneCount()} * (type.isScalable() ? vectorScale : 1);
        const Scalar zero{.bits = WideInt::zero(type.elementBits(function.pointerBits()))};
        for (std::size_t lane = 0; lane < lanes; ++lane)
        {
            result.lanes.push(zero);
        }
    }
    RuntimeValue& result = results[0];
    switch (info.opcode)
    {
    case Opcode::Bitcast:
        castBits(*operands[0], result);
        return {};
    case Opcode::Select:
        select(operands, result);
        return {};
    case Opcode::Freeze:
        for (std::size_t lane = 0; lane < result.lanes.size(); ++lane)
        {
            // Poison becomes the zero that is already there.
            if (!operands[0]->lanes[lane].isPoison)
            {
                result.lanes[lane] = operands[0]->lanes[lane];
            }
        }
        return {};
    case Opcode::Splat:
        std::ranges::fill(result.lanes, operands[0]->scalar());
        return {};
    case Opcode::Extract:
    {
        const std::optional<std::size_t> lane = laneIndex(*operands[1], operands[0]->lanes.size());
        result.lanes[0] =
            lane ? operands[0]->lanes[*lane] : Scalar::poison(result.lanes[0].bits.width());
        return {};
    }
    case Opcode::Insert:
    {
        const std::optional<std::size_t> lane = laneIndex(*operands[2], operands[0]->lanes.size());
        result.lanes = operands[0]->lanes;
        if (lane)
        {
            result.lanes[*lane] = operands[1]->scalar();
        }
        else
        {
            std::ranges::fill(result.lanes, Scalar::poison(result.lanes[0].bits.width()));
        }
        return {};
    }
    case Opcode::Shuffle:
    {
        const std::span<const std::uint32_t> picks = function.shuffleLanes(instruction);
        const std::size_t half = operands[0]->lanes.size();
        for (std::size_t lane = 0; lane < picks.size(); ++lane)
        {
            const std::uint32_t pick = picks[lane];
            result.lanes[lane] = pick == PoisonLane ? Scalar::poison(result.lanes[0].bits.width())
                                                    : operands[pick / half]->lanes[pick % half];
        }
        return {};
    }
    case Opcode::Reduce:
    {
        const SmallVector<Scalar, 1>& lanes = operands[0]->lanes;
        Scalar total = lanes[0];
        for (std::size_t lane = 1; lane < lanes.size(); ++lane)
        {
            total = combine(info.detailAs<CombineKind>(), info.type.element(), total, lanes[lane]);
        }
        result.lanes[0] = std::move(total);
        return {};
    }
    case Opcode::VScale:
        result.lanes[0].bits = WideInt(info.type.intWidth(), vectorScale);
        return {};
    default:
        return evaluateLanes(info, operands, std::span<RuntimeValue>(results));
    }
}

} // namespace blitz::lil
