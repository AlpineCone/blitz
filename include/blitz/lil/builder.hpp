#pragma once

#include "blitz/lil/function.hpp"

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <span>

namespace blitz::lil
{

// Appends instructions to the end of a block. Operand types decide the type of each operation.
class Builder
{
public:
    explicit Builder(Function& target) : function(target) {}

    Builder(Function& target, Block start) : function(target), current(start) {}

    void setBlock(Block block) { current = block; }

    [[nodiscard]] Block block() const { return current; }

    // The position in the source that new instructions come from.
    void setLocation(SourceLocation position) { location = position; }

    // Any operation that has two operands and one result of the same type, and so on.
    Value unary(Opcode opcode, Value operand, Flags flags = {}, std::uint8_t detail = 0);
    Value binary(Opcode opcode, Value left, Value right, Flags flags = {});
    Value ternary(Opcode opcode, Value first, Value second, Value third, Flags flags = {});

    // For operations such as Opcode::AddOverflowS and Opcode::MulWideU.
    struct Pair
    {
        Value first;
        Value second;
    };

    Pair binaryPair(Opcode opcode, Value left, Value right);
    // For Opcode::AddCarry and Opcode::SubBorrow.
    Pair chain(Opcode opcode, Value left, Value right, Value carry);

    Value add(Value left, Value right, Flags flags = {})
    {
        return binary(Opcode::Add, left, right, flags);
    }

    Value subtract(Value left, Value right, Flags flags = {})
    {
        return binary(Opcode::Sub, left, right, flags);
    }

    Value multiply(Value left, Value right, Flags flags = {})
    {
        return binary(Opcode::Mul, left, right, flags);
    }

    Value bitAnd(Value left, Value right) { return binary(Opcode::And, left, right); }

    Value bitOr(Value left, Value right) { return binary(Opcode::Or, left, right); }

    Value bitXor(Value left, Value right) { return binary(Opcode::Xor, left, right); }

    Value negate(Value operand);
    Value invert(Value operand);

    Value compare(IntPredicate predicate, Value left, Value right);
    Value compare(FloatPredicate predicate, Value left, Value right, Flags flags = {});
    // `classes` combines values of FloatClass.
    Value classify(Value operand, std::uint16_t classes);

    // For every operation whose name carries the type of its result.
    Value convert(Opcode opcode, Type type, Value operand, Flags flags = {});

    Value select(Value condition, Value whenTrue, Value whenFalse);
    Value splat(Type vector, Value element);
    Value extract(Value vector, Value index);
    Value insert(Value vector, Value element, Value index);
    Value shuffle(Value left, Value right, std::span<const std::uint32_t> lanes);
    Value reduce(CombineKind kind, Value vector, Flags flags = {});

    // An alignment of zero means the natural one of the type.
    Value load(Type type, Value pointer, std::uint64_t alignment = 0, Flags flags = {});
    void store(Value value, Value pointer, std::uint64_t alignment = 0, Flags flags = {});
    Value loadMasked(Opcode opcode, Value pointer, Value mask, Value other,
                     std::uint64_t alignment = 0);
    void storeMasked(Opcode opcode, Value value, Value pointer, Value mask,
                     std::uint64_t alignment = 0);
    // For the copy, move and fill operations.
    void memory(Opcode opcode, Value to, Value from, Value size, std::uint64_t alignment = 1);
    Value stackAllocate(Value size, std::uint64_t alignment = 16);
    Value stackSave();
    // For operations with a pointer as the only operand and no result, such as `prefetch`.
    void pointerEffect(Opcode opcode, Value pointer);
    Value pointerAdd(Value pointer, Value index, std::uint64_t scale = 1, Flags flags = {});
    Value threadLocalAddress(Symbol symbol);

    Value atomicLoad(Type type, Value pointer, Ordering ordering);
    void atomicStore(Value value, Value pointer, Ordering ordering);
    Value atomicUpdate(CombineKind kind, Value pointer, Value value, Ordering ordering);
    Pair compareExchange(Value pointer, Value expected, Value replacement, Ordering success,
                         Ordering failure, Flags flags = {});
    void fence(Ordering ordering);

    ValueRange call(Symbol callee, std::span<const Value> arguments);
    ValueRange callIndirect(Value callee, const Signature& signature,
                            std::span<const Value> arguments);
    void assume(Value condition);

    // These end the block.
    void jump(Block target, std::span<const Value> arguments = {});
    void branch(Value condition, const TargetOperands& whenTrue, const TargetOperands& whenFalse);
    // The first target is taken when no case matches.
    void switchOn(Value value, std::span<const TargetOperands> targets);
    void ret(std::span<const Value> values = {});

    void ret(std::initializer_list<Value> values)
    {
        ret(std::span<const Value>(values.begin(), values.size()));
    }

    void tailCall(Symbol callee, std::span<const Value> arguments);
    void invoke(Symbol callee, std::span<const Value> arguments, const TargetOperands& normal,
                const TargetOperands& cleanup);
    void unwind(Value exception);
    void trap(TrapReason reason = TrapReason::Explicit);
    void unreachable();

    // Adds any instruction. The methods above all end here.
    Instruction emit(const InstructionInfo& info, std::span<const Value> operands,
                     std::span<const TargetOperands> targets = {},
                     std::span<const Type> results = {});

private:
    Instruction emit(const InstructionInfo& info, std::initializer_list<Value> operands)
    {
        return emit(info, std::span<const Value>(operands.begin(), operands.size()));
    }

    Instruction place(Instruction instruction);
    [[nodiscard]] std::uint8_t alignmentFor(Type type, std::uint64_t alignment) const;

    Function& function;
    Block current;
    SourceLocation location;
};

} // namespace blitz::lil
