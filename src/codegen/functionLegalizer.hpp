#pragma once

#include "blitz/base/arena.hpp"
#include "blitz/lil/builder.hpp"
#include "codegen/floatMath.hpp"
#include "codegen/legalize.hpp"
#include "codegen/livePlan.hpp"
#include "codegen/splitSignature.hpp"
#include "codegen/wordMath.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace blitz::codegen
{

// Rewrites one function.
class FunctionLegalizer
{
public:
    FunctionLegalizer(const lil::Function& function, const lil::Module& declarations,
                      const RuntimeSymbols& runtime, bool canFuse);

    Legalizer::Legalized run();

private:
    using Block = lil::Block;
    using Instruction = lil::Instruction;
    using InstructionInfo = lil::InstructionInfo;
    using Opcode = lil::Opcode;
    using Type = lil::Type;
    using Value = lil::Value;
    using Parts = SmallVector<Value, 8>;

    // The function and its calls, in legalize.cpp

    FunctionLegalizer(const lil::Function& function, const lil::Module& declarations,
                      const RuntimeSymbols& runtime, bool canFuse, SplitSignature&& split);
    void receiveParameters();
    void lower(Instruction instruction);
    void copy(Instruction instruction);
    // The operands without the arguments of targets.
    [[nodiscard]] std::span<const Value> ownOperands(Instruction instruction) const;
    void unsupported(std::string message);

    // The arguments of all targets, split. The operands point into `storage`.
    SmallVector<lil::TargetOperands, 4> splitTargets(Instruction instruction,
                                                     std::vector<Parts>& storage);
    void lowerSwitch(Instruction instruction);
    void lowerCall(Instruction instruction);
    void lowerReturn(Instruction instruction);
    Parts receive(Type type, const Passing& passing, std::span<const Value>& incoming);
    Parts receiveResults(const lil::Signature& signature, const SplitSignature& split,
                         std::span<const Value> incoming, Value memory);
    Parts loadResults(std::span<const Type> types, Value memory);

    [[nodiscard]] std::uint64_t naturalAlignment(Type type) const
    {
        return lil::memoryLayout(type, result.module().layout()).alignment;
    }

    // Values, in legalizeValues.cpp

    // Where the parts of an original value are.
    std::span<const Value> parts(Value value);
    Parts constantParts(Value value);
    Parts poisonParts(Type type);
    void define(Value value, std::span<const Value> parts);

    Value single(Value value) { return parts(value)[0]; }

    // One lane of a vector. A scalar is the same for each lane.
    Words lane(Value value, std::size_t index);

    [[nodiscard]] Type typeOf(Value value) const { return source.type(value); }

    // The value of a lane as an integer, and back.
    Words toInteger(Type element, const Words& value);
    Words fromInteger(Type element, const Words& bits);
    // The lanes one after another in whole words, and back.
    Words pack(Value value);
    Parts unpack(const Words& words, Type type);

    // Joins the parts for a call that wants them as one value, and splits them again.
    Value toWhole(Type whole, Value value);
    Parts fromWhole(Type whole, Value value, Type type);

    void lowerLanes(Instruction instruction);
    // An operation on a single lane.
    SmallVector<Words, 2> lowerElement(const InstructionInfo& info, std::span<const Type> types,
                                       std::span<const Words> operands);
    // Whether the processor has an operation that some lack.
    [[nodiscard]] bool hasOwn(const InstructionInfo& info) const;

    void lowerBitcast(Instruction instruction);
    void lowerExtract(Instruction instruction);
    void lowerInsert(Instruction instruction);
    void lowerShuffle(Instruction instruction);
    void lowerReduce(Instruction instruction);

    void lowerLoad(Instruction instruction);
    void lowerStore(Instruction instruction);
    void lowerMasked(Instruction instruction);
    Parts loadValue(Type type, Value address, std::uint64_t alignment, lil::Flags flags);
    void storeValue(Value value, Value address, std::uint64_t alignment, lil::Flags flags);
    // A scalar in memory of its own, which can end in padding.
    Words loadScalar(Type type, Value address, std::uint64_t alignment, lil::Flags flags);
    void storeScalar(Type type, const Words& value, Value address, std::uint64_t alignment,
                     lil::Flags flags);
    // A lane that takes whole bytes, right next to others.
    Words loadLane(Type element, Value address, std::uint64_t alignment, lil::Flags flags);
    void storeLane(Type element, const Words& value, Value address, std::uint64_t alignment,
                   lil::Flags flags);
    // Exactly the bytes that hold the bits.
    Words loadBits(Value address, std::uint64_t bits, std::uint64_t alignment, lil::Flags flags);
    void storeBits(const Words& words, Value address, std::uint64_t bits, std::uint64_t alignment,
                   lil::Flags flags);
    Value offsetBy(Value address, std::uint64_t bytes);

    [[nodiscard]] std::uint32_t bitsOf(Type element) const
    {
        return element.elementBits(source.pointerBits());
    }

    const lil::Function& source;
    SplitSignature ownSplit;
    lil::Function result;
    lil::Builder builder;
    ScratchMemory scratch;
    WordMath math;
    FloatMath floats;

    Arena arena;
    // The parts of each original value. Empty for a value that is not known yet.
    std::vector<std::span<const Value>> partsOf;
    SmallVector<Block, 0> blocks; // For each original block, the new one.
    LivePlan plan;
    bool hasFma;        // For `f64`. An `f32` can use the larger type instead.
    Value resultMemory; // Where the caller wants the results.
    Instruction current;
    std::vector<GenerateError> errors;
};

} // namespace blitz::codegen
