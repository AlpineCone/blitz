#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/handle.hpp"
#include "blitz/base/hashMap.hpp"
#include "blitz/base/smallVector.hpp"
#include "blitz/lil/operation.hpp"
#include "blitz/lil/signature.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::lil
{

class Module;

using Value = Handle<struct ValueTag>;
using Instruction = Handle<struct InstructionTag>;
using Block = Handle<struct BlockTag>;
using Symbol = Handle<struct SymbolTag>;                   // A function or global of the module.
using SignatureHandle = Handle<struct SignatureHandleTag>; // A signature used by indirect calls.

enum class ValueKind : std::uint8_t
{
    Result,
    Parameter,
    Slot,
    // The rest are constants. Equal constants of a function share one value.
    Bits, // An integer, a float or the null pointer.
    Poison,
    Address, // The address of a function or global.
    Splat,   // A vector whose lanes are all equal.
    Vector   // A vector with different lanes.
};

struct ValueData
{
    Type type;
    // Depends on the kind: the instruction, block, slot, symbol or lane value, or a position in
    // the pool for bits and vectors.
    std::uint32_t owner = 0;
    ValueKind kind = ValueKind::Poison;
    std::uint16_t index = 0; // The number of the result or parameter.

    friend bool operator==(const ValueData&, const ValueData&) = default;
};

static_assert(sizeof(ValueData) == 16);

// One way to leave a block.
struct BlockTarget
{
    Block block;
    std::uint32_t argumentCount = 0;
    Value caseValue = {};     // The constant that selects this target of a switch.
    std::uint32_t weight = 0; // How likely it is compared with the others. Zero means unknown.
};

// Everything about an instruction except its operands, results and targets.
struct InstructionInfo
{
    Opcode opcode = Opcode::Erased;
    std::uint8_t detail = 0; // The predicate, rounding mode and so on. See DetailKind.
    std::uint8_t alignmentLog2 = 0;
    Ordering ordering = Ordering::Relaxed;
    Ordering failureOrdering = Ordering::Relaxed; // For a compare-exchange that does not write.
    Flags flags = {};
    Type type = {}; // The type in the name of the operation.
    // The scale of `ptr.add`, the classes of `fclass`, or the callee or signature of a call.
    std::uint64_t immediate = 0;

    [[nodiscard]] std::uint64_t alignment() const { return std::uint64_t{1} << alignmentLog2; }

    template <typename Detail>
    [[nodiscard]] Detail detailAs() const
    {
        return static_cast<Detail>(detail);
    }

    [[nodiscard]] Symbol symbol() const { return Symbol(immediate); }

    [[nodiscard]] SignatureHandle signature() const { return SignatureHandle(immediate); }
};

// The operands of a new instruction that leaves its block.
struct TargetOperands
{
    Block block;
    std::span<const Value> arguments = {};
    Value caseValue = {};
    std::uint32_t weight = 0;
};

struct SlotData
{
    std::uint64_t size;
    std::uint64_t alignment;
    Value address;
};

// Values that follow each other, such as the results of an instruction.
class ValueRange
{
public:
    class Iterator
    {
    public:
        // NOLINTBEGIN(readability-identifier-naming): names required by the standard
        using value_type = Value;
        using difference_type = std::ptrdiff_t;
        // NOLINTEND(readability-identifier-naming)

        Iterator() = default;

        explicit Iterator(std::uint32_t start) : position(start) {}

        Value operator*() const { return Value(position); }

        Iterator& operator++()
        {
            ++position;
            return *this;
        }

        Iterator operator++(int) { return Iterator(position++); }

        friend bool operator==(Iterator, Iterator) = default;

    private:
        std::uint32_t position = 0;
    };

    ValueRange(Value first, std::uint32_t length)
        : start(length == 0 ? 0 : first.index()), count(length)
    {}

    [[nodiscard]] std::size_t size() const { return count; }

    [[nodiscard]] bool empty() const { return count == 0; }

    [[nodiscard]] Value operator[](std::size_t index) const
    {
        check(index < count, "result index out of range");
        return Value(start + index);
    }

    [[nodiscard]] Iterator begin() const { return Iterator(start); }

    [[nodiscard]] Iterator end() const { return Iterator(start + count); }

private:
    std::uint32_t start;
    std::uint32_t count;
};

// Walks a linked list of blocks or instructions. The current item may be removed while walking.
template <typename Item, typename Owner>
class LinkedRange
{
public:
    class Iterator
    {
    public:
        // NOLINTBEGIN(readability-identifier-naming): names required by the standard
        using value_type = Item;
        using difference_type = std::ptrdiff_t;
        // NOLINTEND(readability-identifier-naming)

        Iterator() = default;

        Iterator(const Owner* list, Item item) : owner(list), current(item) { findNext(); }

        Item operator*() const { return current; }

        Iterator& operator++()
        {
            current = following;
            findNext();
            return *this;
        }

        Iterator operator++(int)
        {
            const Iterator old = *this;
            ++*this;
            return old;
        }

        friend bool operator==(const Iterator& left, const Iterator& right)
        {
            return left.current == right.current;
        }

    private:
        void findNext() { following = current.isValid() ? owner->next(current) : Item(); }

        const Owner* owner = nullptr;
        Item current;
        Item following;
    };

    LinkedRange(const Owner* list, Item item) : owner(list), first(item) {}

    [[nodiscard]] Iterator begin() const { return Iterator(owner, first); }

    [[nodiscard]] Iterator end() const { return Iterator(owner, Item()); }

    [[nodiscard]] bool empty() const { return !first.isValid(); }

private:
    const Owner* owner;
    Item first;
};

enum class InlineHint : std::uint8_t
{
    None,
    Prefer,
    Never
};

// A function: its signature, and unless it is only declared, its blocks. Copies are independent.
// Different functions can be changed from different threads at the same time.
class Function
{
public:
    Function(const Module& parent, Symbol own, Signature givenSignature);

    [[nodiscard]] const Module& module() const { return *owner; }

    [[nodiscard]] Symbol symbol() const { return self; }

    [[nodiscard]] const Signature& signature() const { return ownSignature; }

    [[nodiscard]] bool isDeclaration() const { return !firstBlock.isValid(); }

    [[nodiscard]] std::uint32_t pointerBits() const { return pointerWidth; }

    // The integer type that is as wide as a pointer.
    [[nodiscard]] Type sizeType() const { return Type::integer(pointerWidth); }

    InlineHint inlineHint = InlineHint::None;
    bool isCold = false;

    // Blocks. The first one is the entry, and its parameters are those of the function.

    // Adds the entry block with the parameters of the signature.
    Block addEntry();
    Block addBlock(); // At the end of the function.
    Value addParameter(Block block, Type type);
    // The block must be empty and not a target.
    void removeBlock(Block block);
    void moveBlock(Block block, Block before);

    [[nodiscard]] Block entry() const { return firstBlock; }

    [[nodiscard]] Block next(Block block) const { return data(block).next; }

    [[nodiscard]] LinkedRange<Block, Function> blocks() const { return {this, firstBlock}; }

    // An upper bound for block numbers, for tables indexed by block.
    [[nodiscard]] std::size_t blockCapacity() const { return blockTable.size(); }

    [[nodiscard]] std::span<const Value> parameters(Block block) const
    {
        return data(block).parameters;
    }

    [[nodiscard]] std::span<const Value> parameters() const { return parameters(firstBlock); }

    // The last instruction if it ends the block, otherwise an invalid handle.
    [[nodiscard]] Instruction terminator(Block block) const;

    // Values

    [[nodiscard]] const ValueData& data(Value value) const { return valueTable[value.index()]; }

    [[nodiscard]] Type type(Value value) const { return data(value).type; }

    [[nodiscard]] std::size_t valueCapacity() const { return valueTable.size(); }

    [[nodiscard]] bool isConstant(Value value) const { return data(value).kind >= ValueKind::Bits; }

    // The instruction that defines a value of kind Result.
    [[nodiscard]] Instruction definition(Value value) const;

    // Constants

    Value intConstant(Type type, const WideInt& value); // A vector type gives a splat.
    Value intConstant(Type type, std::int64_t value);
    Value floatConstant(Type type, const FloatValue& value);
    Value floatConstant(Type type, double value); // Rounds to the type.
    Value nullPointer(Type type = Type::pointer());
    Value poison(Type type);
    Value address(Symbol symbol);
    Value splatConstant(Type vector, Value lane);
    // Equal lanes give a splat, and all poison gives poison.
    Value vectorConstant(Type vector, std::span<const Value> lanes);

    // The bits of an integer, float or null constant. A splat gives those of its lane.
    [[nodiscard]] std::optional<WideInt> constantBits(Value value) const;
    [[nodiscard]] std::optional<FloatValue> constantFloat(Value value) const;
    // The same bits when they fit into one word, which is quicker. Poison counts as zero.
    [[nodiscard]] std::optional<std::uint64_t> constantWord(Value value) const;
    // The lanes of a constant of kind Vector.
    [[nodiscard]] SmallVector<Value, 16> constantLanes(Value value) const;

    // Stack slots

    Value addSlot(std::uint64_t size, std::uint64_t alignment);

    [[nodiscard]] std::span<const SlotData> slots() const { return slotTable; }

    [[nodiscard]] const SlotData& slot(Value address) const
    {
        return slotTable[data(address).owner];
    }

    // Instructions. A new one belongs to no block.

    // `variableResults` gives the result types of operations whose table entry does not.
    Instruction create(const InstructionInfo& info, std::span<const Value> operands,
                       std::span<const TargetOperands> targets = {},
                       std::span<const Type> variableResults = {});
    Instruction createShuffle(Type type, Value left, Value right,
                              std::span<const std::uint32_t> lanes);

    void append(Block block, Instruction instruction);
    void insertBefore(Instruction position, Instruction instruction);
    // Takes a pure instruction out of its block, so that it floats.
    void detach(Instruction instruction);
    // The results must be unused.
    void erase(Instruction instruction);

    [[nodiscard]] const InstructionInfo& info(Instruction instruction) const
    {
        return data(instruction).info;
    }

    [[nodiscard]] InstructionInfo& info(Instruction instruction) { return data(instruction).info; }

    [[nodiscard]] Opcode opcode(Instruction instruction) const { return info(instruction).opcode; }

    [[nodiscard]] std::span<const Value> operands(Instruction instruction) const;
    void setOperand(Instruction instruction, std::size_t index, Value value);

    [[nodiscard]] ValueRange results(Instruction instruction) const
    {
        const InstructionData& item = data(instruction);
        return {item.firstResult, item.resultCount};
    }

    // The first result.
    [[nodiscard]] Value result(Instruction instruction) const { return results(instruction)[0]; }

    [[nodiscard]] std::span<const BlockTarget> targets(Instruction instruction) const;
    [[nodiscard]] std::span<const Value> targetArguments(Instruction instruction,
                                                         std::size_t index) const;
    // The lanes that a shuffle picks. PoisonLane marks a poison lane.
    [[nodiscard]] std::span<const std::uint32_t> shuffleLanes(Instruction instruction) const;

    // The block that holds the instruction, or an invalid handle if it floats.
    [[nodiscard]] Block block(Instruction instruction) const { return data(instruction).block; }

    [[nodiscard]] Instruction next(Instruction instruction) const { return data(instruction).next; }

    [[nodiscard]] Instruction firstInstruction(Block block) const { return data(block).first; }

    [[nodiscard]] LinkedRange<Instruction, Function> instructions(Block block) const
    {
        return {this, data(block).first};
    }

    // An upper bound for instruction numbers, for tables indexed by instruction.
    [[nodiscard]] std::size_t instructionCapacity() const { return instructionTable.size(); }

    [[nodiscard]] bool isFloating(Instruction instruction) const
    {
        return opcode(instruction) != Opcode::Erased && !block(instruction).isValid();
    }

    [[nodiscard]] bool hasFloating() const { return floatingCount != 0; }

    // Signatures

    SignatureHandle addSignature(const Signature& signature);

    [[nodiscard]] const Signature& signature(SignatureHandle handle) const
    {
        return signatureTable[handle.index()];
    }

    // The signature that a call instruction uses.
    [[nodiscard]] const Signature& calleeSignature(Instruction call) const;

    // Names and source positions are optional. Names only help people who read the text form.

    // Appends a number when the name is taken, and ignores names that the text form cannot hold.
    void setName(Value value, std::string_view name);
    void setName(Block block, std::string_view name);

    [[nodiscard]] std::string_view name(Value value) const { return valueNames.find(value); }

    [[nodiscard]] std::string_view name(Block block) const { return blockNames.find(block); }

    void setLocation(Instruction instruction, SourceLocation location);
    [[nodiscard]] SourceLocation location(Instruction instruction) const;

private:
    struct InstructionData
    {
        InstructionInfo info;
        Block block = {};
        Instruction previous = {};
        Instruction next = {};
        std::uint32_t operandCount = 0;
        std::array<Value, 3> shortOperands = {}; // Used when they fit.
        std::uint32_t poolStart = 0;             // Used when they do not.
        Value firstResult = {};
        std::uint32_t resultCount = 0;
        std::uint32_t extraStart = 0; // Targets, or the lanes of a shuffle.
        std::uint32_t extraCount = 0;
    };

    struct BlockData
    {
        Block previous;
        Block next;
        Instruction first;
        Instruction last;
        SmallVector<Value, 4> parameters;
    };

    // Names of blocks or values. Most functions made by a frontend have none.
    template <typename Item>
    class NameTable
    {
    public:
        void assign(Item item, std::string_view name);

        [[nodiscard]] std::string_view find(Item item) const
        {
            const std::uint32_t* position = names.find(item);
            return position != nullptr ? texts[*position] : std::string_view();
        }

    private:
        HashMap<Item, std::uint32_t> names; // Positions in `texts`.
        HashMap<std::string, Item> owners;
        std::vector<std::string> texts;
    };

    [[nodiscard]] const InstructionData& data(Instruction instruction) const
    {
        return instructionTable[instruction.index()];
    }

    [[nodiscard]] InstructionData& data(Instruction instruction)
    {
        return instructionTable[instruction.index()];
    }

    [[nodiscard]] const BlockData& data(Block block) const { return blockTable[block.index()]; }

    [[nodiscard]] BlockData& data(Block block) { return blockTable[block.index()]; }

    Value addValue(const ValueData& value);
    Value addConstant(Type type, ValueKind kind, std::span<const std::uint64_t> content);
    [[nodiscard]] std::uint64_t constantHash(Value value) const;
    [[nodiscard]] std::span<const std::uint64_t> constantContent(const ValueData& value) const;

    const Module* owner;
    Symbol self;
    std::uint32_t pointerWidth;
    Signature ownSignature;

    SmallVector<ValueData, 0> valueTable;
    SmallVector<InstructionData, 0> instructionTable;
    SmallVector<BlockData, 0> blockTable;
    Block firstBlock;
    Block lastBlock;
    std::size_t floatingCount = 0;

    SmallVector<Value, 0> operandPool; // Operands of instructions with more than three.
    SmallVector<BlockTarget, 0> targetPool;
    SmallVector<std::uint32_t, 0> lanePool;
    SmallVector<std::uint64_t, 0> constantPool;
    HashIndex constantIndex;
    SmallVector<SlotData, 0> slotTable;
    SmallVector<Signature, 0> signatureTable;

    NameTable<Value> valueNames;
    NameTable<Block> blockNames;
    SmallVector<SourceLocation, 0> locations;
};

// Marks a lane of a shuffle that gives poison.
inline constexpr std::uint32_t PoisonLane = 0xffffffff;

} // namespace blitz::lil
