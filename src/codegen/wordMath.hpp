#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/lil/builder.hpp"
#include "codegen/runtimeFunctions.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace blitz::codegen
{

// Stack slots for the time of one operation.
class ScratchMemory
{
public:
    explicit ScratchMemory(lil::Function& target) : function(target) {}

    // At least `size` bytes, aligned to 16.
    lil::Value take(std::uint64_t size);

    // Everything taken so far can be used again.
    void releaseAll();

private:
    struct Slot
    {
        lil::Value address;
        std::uint64_t size;
        bool isTaken;
    };

    lil::Function& function;
    std::vector<Slot> slots;
};

// The parts of an integer, lowest first. Every part has 64 bits, except that the last one has
// only the bits that remain.
using Words = SmallVector<lil::Value, 4>;

// Writes operations on integers of any width as operations on integers of up to 64 bits.
class WordMath
{
public:
    using Opcode = lil::Opcode;
    using Type = lil::Type;
    using Value = lil::Value;

    WordMath(lil::Function& target, lil::Builder& writer, ScratchMemory& memory,
             const RuntimeSymbols& runtimeSymbols)
        : function(target), builder(writer), scratch(memory), runtime(runtimeSymbols)
    {}

    static std::size_t wordCount(std::uint32_t width) { return (width + 63) / 64; }

    static Type wordType(std::uint32_t width, std::size_t index)
    {
        return index + 1 < wordCount(width)
                   ? Type::integer(64)
                   : Type::integer(width - 64 * static_cast<std::uint32_t>(index));
    }

    Words constant(const WideInt& value);

    Words constant(std::uint32_t width, std::int64_t value)
    {
        return constant(WideInt::fromSigned(width, value));
    }

    // Any integer operation whose results have the type of its operands or are an `i1`.
    // Every operand and result has its own words.
    SmallVector<Words, 2> apply(const lil::InstructionInfo& info, std::uint32_t width,
                                std::span<const Words> operands);

    // Changes the width.
    Words resize(const Words& value, std::uint32_t width, std::uint32_t newWidth,
                 Signedness signedness);
    Words select(Value condition, const Words& whenTrue, const Words& whenFalse);
    Value compare(lil::IntPredicate predicate, std::uint32_t width, const Words& left,
                  const Words& right);

    // The value as whole words in memory.
    Value spill(const Words& value, std::uint32_t width, Signedness signedness);
    Value wordAt(Value address, std::size_t index);
    Words loadWords(Value address, std::size_t count);
    void storeWords(std::span<const Value> words, Value address);
    // The first bits of whole words.
    Words narrow(Words words, std::uint32_t width);
    // Whole words, with the unused bits of the last one filled.
    Words widen(Words value, std::uint32_t width, Signedness signedness);
    // Shifts by a fixed amount below the width of all words together. Takes whole words.
    Words shiftLeft(const Words& words, std::uint32_t amount);
    Words shiftRight(const Words& words, std::uint32_t amount, Value fill);

    // The absolute value of whole words.
    Words absolute(const Words& words) { return negateIf(signMask(words, 64), words); }

    lil::ValueRange callRuntime(RuntimeFunction callee, std::span<const Value> arguments)
    {
        return builder.call(runtime[callee], arguments);
    }

    Value isNegative(const Words& value, std::uint32_t width);
    Words negate(const Words& value, std::uint32_t width);
    // Stops the program with `overflow` if the condition is true.
    void trapIf(Value condition);

    Value number(std::int64_t value) { return function.intConstant(Type::integer(64), value); }

private:
    struct Sum
    {
        Words words;
        Value carry; // Or the borrow.
    };

    Words bitwise(Opcode opcode, const Words& left, const Words& right);
    // Adds or subtracts, starting with a carry or borrow if there is one.
    Sum chain(Opcode opcode, const Words& left, const Words& right, Value carryIn = {});
    Value signedOverflow(bool isAddition, const Words& left, const Words& right, const Words& sum);
    // The low `count` words of the product of whole words.
    Words product(const Words& left, const Words& right, std::size_t count);
    // All words of the product of two values.
    Words fullProduct(const Words& left, const Words& right, std::uint32_t width,
                      Signedness signedness);
    Sum overflowing(Opcode opcode, const Words& left, const Words& right, std::uint32_t width);
    Words saturating(Opcode opcode, const Words& left, const Words& right, std::uint32_t width);
    Words divide(Opcode opcode, const Words& left, const Words& right, std::uint32_t width,
                 lil::Flags flags);

    // An amount modulo the width, as one word.
    Value reduceAmount(const Words& amount, std::uint32_t width, bool isInRange);
    // Shifts the words of `high` on top of `low` by less than the size of one of them. Gives the
    // upper half of the result for the left, and the lower half for the right.
    Words joined(bool isLeft, const Words& high, const Words& low, Value amount);
    Words shift(const lil::InstructionInfo& info, std::uint32_t width,
                std::span<const Words> operands);
    Words funnel(bool isLeft, std::uint32_t width, const Words& high, const Words& low,
                 Value amount);

    Value countOnes(const Words& value, std::uint32_t width);
    Value countZeros(bool fromTop, const Words& value);
    Words reversed(Opcode opcode, const Words& value, std::uint32_t width);

    Words zeros(std::size_t count);
    // An integer that fits into one word.
    Words fromWord(Value word, std::uint32_t width);
    // All ones if the value is negative, otherwise zero.
    Value signMask(const Words& value, std::uint32_t width);
    // Negates whole words if the mask is all ones, and keeps them if it is zero.
    Words negateIf(Value mask, const Words& words);
    // Whether any of the words is not zero.
    Value isAnySet(std::span<const Value> words);

    [[nodiscard]] bool isZero(Value word) const { return function.constantWord(word) == 0; }

    Value choose(Value condition, Value whenTrue, Value whenFalse);

    Value flip(Value condition)
    {
        return builder.bitXor(condition, function.intConstant(Type::boolean(), 1));
    }

    lil::Function& function;
    lil::Builder& builder;
    ScratchMemory& scratch;
    const RuntimeSymbols& runtime;
};

} // namespace blitz::codegen
