#include "blitz/lil/builder.hpp"

#include "blitz/lil/module.hpp"

#include <array>
#include <bit>

namespace blitz::lil
{

Instruction Builder::place(Instruction instruction)
{
    check(!function.terminator(current).isValid(), "the block already ended");
    function.append(current, instruction);
    if (location.isValid())
    {
        function.setLocation(instruction, location);
    }
    return instruction;
}

Instruction Builder::emit(const InstructionInfo& info, std::span<const Value> operands,
                          std::span<const TargetOperands> targets, std::span<const Type> results)
{
    return place(function.create(info, operands, targets, results));
}

std::uint8_t Builder::alignmentFor(Type type, std::uint64_t alignment) const
{
    if (alignment == 0)
    {
        alignment = memoryLayout(type, function.module().layout()).alignment;
    }
    check(std::has_single_bit(alignment), "alignment must be a power of two");
    return static_cast<std::uint8_t>(std::countr_zero(alignment));
}

Value Builder::unary(Opcode opcode, Value operand, Flags flags, std::uint8_t detail)
{
    return function.result(
        emit({.opcode = opcode, .detail = detail, .flags = flags, .type = function.type(operand)},
             {operand}));
}

Value Builder::binary(Opcode opcode, Value left, Value right, Flags flags)
{
    return function.result(
        emit({.opcode = opcode, .flags = flags, .type = function.type(left)}, {left, right}));
}

Value Builder::ternary(Opcode opcode, Value first, Value second, Value third, Flags flags)
{
    return function.result(emit({.opcode = opcode, .flags = flags, .type = function.type(first)},
                                {first, second, third}));
}

Builder::Pair Builder::binaryPair(Opcode opcode, Value left, Value right)
{
    const Instruction made = emit({.opcode = opcode, .type = function.type(left)}, {left, right});
    return {.first = function.results(made)[0], .second = function.results(made)[1]};
}

Builder::Pair Builder::chain(Opcode opcode, Value left, Value right, Value carry)
{
    const Instruction made =
        emit({.opcode = opcode, .type = function.type(left)}, {left, right, carry});
    return {.first = function.results(made)[0], .second = function.results(made)[1]};
}

Value Builder::negate(Value operand)
{
    return subtract(function.intConstant(function.type(operand), 0), operand);
}

Value Builder::invert(Value operand)
{
    return bitXor(operand, function.intConstant(function.type(operand), -1));
}

Value Builder::compare(IntPredicate predicate, Value left, Value right)
{
    return function.result(emit({.opcode = Opcode::Compare,
                                 .detail = static_cast<std::uint8_t>(predicate),
                                 .type = function.type(left)},
                                {left, right}));
}

Value Builder::compare(FloatPredicate predicate, Value left, Value right, Flags flags)
{
    return function.result(emit({.opcode = Opcode::FCompare,
                                 .detail = static_cast<std::uint8_t>(predicate),
                                 .flags = flags,
                                 .type = function.type(left)},
                                {left, right}));
}

Value Builder::classify(Value operand, std::uint16_t classes)
{
    return function.result(
        emit({.opcode = Opcode::FClass, .type = function.type(operand), .immediate = classes},
             {operand}));
}

Value Builder::convert(Opcode opcode, Type type, Value operand, Flags flags)
{
    return function.result(emit({.opcode = opcode, .flags = flags, .type = type}, {operand}));
}

Value Builder::select(Value condition, Value whenTrue, Value whenFalse)
{
    return function.result(emit({.opcode = Opcode::Select, .type = function.type(whenTrue)},
                                {condition, whenTrue, whenFalse}));
}

Value Builder::splat(Type vector, Value element)
{
    return convert(Opcode::Splat, vector, element);
}

Value Builder::extract(Value vector, Value index)
{
    return binary(Opcode::Extract, vector, index);
}

Value Builder::insert(Value vector, Value element, Value index)
{
    return ternary(Opcode::Insert, vector, element, index);
}

Value Builder::shuffle(Value left, Value right, std::span<const std::uint32_t> lanes)
{
    const Type type =
        Type::vector(function.type(left).element(), static_cast<std::uint32_t>(lanes.size()));
    return function.result(place(function.createShuffle(type, left, right, lanes)));
}

Value Builder::reduce(CombineKind kind, Value vector, Flags flags)
{
    return unary(Opcode::Reduce, vector, flags, static_cast<std::uint8_t>(kind));
}

Value Builder::load(Type type, Value pointer, std::uint64_t alignment, Flags flags)
{
    return function.result(emit({.opcode = Opcode::Load,
                                 .alignmentLog2 = alignmentFor(type, alignment),
                                 .flags = flags,
                                 .type = type},
                                {pointer}));
}

void Builder::store(Value value, Value pointer, std::uint64_t alignment, Flags flags)
{
    const Type type = function.type(value);
    emit({.opcode = Opcode::Store,
          .alignmentLog2 = alignmentFor(type, alignment),
          .flags = flags,
          .type = type},
         {value, pointer});
}

Value Builder::loadMasked(Opcode opcode, Value pointer, Value mask, Value other,
                          std::uint64_t alignment)
{
    // Each lane is accessed on its own, so the alignment is that of a lane.
    const Type type = function.type(other);
    return function.result(emit(
        {.opcode = opcode, .alignmentLog2 = alignmentFor(type.element(), alignment), .type = type},
        {pointer, mask, other}));
}

void Builder::storeMasked(Opcode opcode, Value value, Value pointer, Value mask,
                          std::uint64_t alignment)
{
    const Type type = function.type(value);
    emit({.opcode = opcode, .alignmentLog2 = alignmentFor(type.element(), alignment), .type = type},
         {value, pointer, mask});
}

void Builder::memory(Opcode opcode, Value to, Value from, Value size, std::uint64_t alignment)
{
    emit({.opcode = opcode, .alignmentLog2 = alignmentFor({}, alignment)}, {to, from, size});
}

Value Builder::stackAllocate(Value size, std::uint64_t alignment)
{
    return function.result(
        emit({.opcode = Opcode::StackAlloc, .alignmentLog2 = alignmentFor({}, alignment)}, {size}));
}

Value Builder::stackSave()
{
    return function.result(emit({.opcode = Opcode::StackSave}, {}));
}

void Builder::pointerEffect(Opcode opcode, Value pointer)
{
    emit({.opcode = opcode}, {pointer});
}

Value Builder::pointerAdd(Value pointer, Value index, std::uint64_t scale, Flags flags)
{
    return function.result(emit({.opcode = Opcode::PtrAdd,
                                 .flags = flags,
                                 .type = function.type(pointer),
                                 .immediate = scale},
                                {pointer, index}));
}

Value Builder::threadLocalAddress(Symbol symbol)
{
    return function.result(emit({.opcode = Opcode::TlsAddr, .immediate = symbol.index()}, {}));
}

Value Builder::atomicLoad(Type type, Value pointer, Ordering ordering)
{
    return function.result(
        emit({.opcode = Opcode::AtomicLoad, .ordering = ordering, .type = type}, {pointer}));
}

void Builder::atomicStore(Value value, Value pointer, Ordering ordering)
{
    emit({.opcode = Opcode::AtomicStore, .ordering = ordering, .type = function.type(value)},
         {value, pointer});
}

Value Builder::atomicUpdate(CombineKind kind, Value pointer, Value value, Ordering ordering)
{
    return function.result(emit({.opcode = Opcode::AtomicRmw,
                                 .detail = static_cast<std::uint8_t>(kind),
                                 .ordering = ordering,
                                 .type = function.type(value)},
                                {pointer, value}));
}

Builder::Pair Builder::compareExchange(Value pointer, Value expected, Value replacement,
                                       Ordering success, Ordering failure, Flags flags)
{
    const Instruction made = emit({.opcode = Opcode::AtomicCas,
                                   .ordering = success,
                                   .failureOrdering = failure,
                                   .flags = flags,
                                   .type = function.type(expected)},
                                  {pointer, expected, replacement});
    return {.first = function.results(made)[0], .second = function.results(made)[1]};
}

void Builder::fence(Ordering ordering)
{
    emit({.opcode = Opcode::Fence, .ordering = ordering}, {});
}

ValueRange Builder::call(Symbol callee, std::span<const Value> arguments)
{
    const Function* target = function.module().function(callee);
    check(target != nullptr, "only functions can be called");
    return function.results(emit({.opcode = Opcode::Call, .immediate = callee.index()}, arguments,
                                 {}, target->signature().results));
}

ValueRange Builder::callIndirect(Value callee, const Signature& signature,
                                 std::span<const Value> arguments)
{
    SmallVector<Value, 8> operands{callee};
    operands.append(arguments);
    const SignatureHandle handle = function.addSignature(signature);
    return function.results(emit({.opcode = Opcode::CallIndirect, .immediate = handle.index()},
                                 operands, {}, signature.results));
}

void Builder::assume(Value condition)
{
    emit({.opcode = Opcode::Assume}, {condition});
}

void Builder::jump(Block target, std::span<const Value> arguments)
{
    const TargetOperands list[] = {{.block = target, .arguments = arguments}};
    emit({.opcode = Opcode::Jump}, std::span<const Value>(), list);
}

void Builder::branch(Value condition, const TargetOperands& whenTrue,
                     const TargetOperands& whenFalse)
{
    const TargetOperands list[] = {whenTrue, whenFalse};
    emit({.opcode = Opcode::Branch}, {&condition, 1}, list);
}

void Builder::switchOn(Value value, std::span<const TargetOperands> targets)
{
    emit({.opcode = Opcode::Switch, .type = function.type(value)}, {&value, 1}, targets);
}

void Builder::ret(std::span<const Value> values)
{
    emit({.opcode = Opcode::Return}, values);
}

void Builder::tailCall(Symbol callee, std::span<const Value> arguments)
{
    emit({.opcode = Opcode::TailCall, .immediate = callee.index()}, arguments);
}

void Builder::invoke(Symbol callee, std::span<const Value> arguments, const TargetOperands& normal,
                     const TargetOperands& cleanup)
{
    const TargetOperands list[] = {normal, cleanup};
    emit({.opcode = Opcode::Invoke, .immediate = callee.index()}, arguments, list);
}

void Builder::unwind(Value exception)
{
    emit({.opcode = Opcode::Unwind}, {exception});
}

void Builder::trap(TrapReason reason)
{
    emit({.opcode = Opcode::Trap, .detail = static_cast<std::uint8_t>(reason)}, {});
}

void Builder::unreachable()
{
    emit({.opcode = Opcode::Unreachable}, {});
}

} // namespace blitz::lil
