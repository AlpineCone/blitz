#pragma once

#include "backend/x86/callLayout.hpp"
#include "backend/x86/encoder.hpp"
#include "blitz/base/wideInt.hpp"
#include "blitz/lil/controlFlow.hpp"
#include "blitz/lil/module.hpp"
#include "codegen/backend.hpp"
#include "codegen/valueTracker.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>

namespace blitz::x86
{

// What the value tracker needs to know about x86-64.
class TrackedMachine
{
public:
    using Register = x86::Register;
    static constexpr unsigned registerCount = RegisterCount;
    // rbx and r12 to r15.
    static constexpr std::uint32_t preserved = 0xf008;
    // Everything except rsp and rbp.
    static constexpr std::uint32_t generalRegisters = 0xffcf;
    static constexpr std::uint32_t vectorRegisters = 0xffff0000;

    explicit TrackedMachine(Encoder& writer) : encoder(writer) {}

    static std::uint32_t allocatable(codegen::Storage storage)
    {
        return storage == codegen::Storage::Float ? vectorRegisters : generalRegisters;
    }

    void store(std::int32_t slot, Register from, const codegen::StorageInfo& info);
    void load(Register to, std::int32_t slot, const codegen::StorageInfo& info);
    void copy(Register to, Register from, const codegen::StorageInfo& info);

private:
    Encoder& encoder;
};

// The outcome of a comparison in the processor flags. Some float comparisons need two tests.
struct FlagTest
{
    Condition first = Condition::NotEqual;
    std::optional<Condition> second = {};
    bool needsBoth = false; // Otherwise one of the two is enough.

    [[nodiscard]] FlagTest negated() const
    {
        FlagTest result = {.first = negate(first), .needsBoth = !needsBoth};
        if (second)
        {
            result.second = negate(*second);
        }
        return result;
    }
};

// Turns LIL into machine code in one pass, for the levels O0 and O1. It handles one operation
// after the other and only looks one ahead, to join comparisons with branches and address
// calculations with memory accesses.
//
// Integers keep unspecified bits above their width in registers and slots. Operations that
// would notice extend their operands first.
class FastGenerator final : public codegen::FunctionGenerator
{
public:
    explicit FastGenerator(const CpuFeatures& cpu);

    codegen::FunctionCode generate(const lil::Function& function) override;

private:
    using Instruction = lil::Instruction;
    using Opcode = lil::Opcode;
    using Storage = codegen::Storage;
    using StorageInfo = codegen::StorageInfo;
    using Type = lil::Type;
    using Value = lil::Value;

    // Functions as a whole, in fastGenerator.cpp

    void start(const lil::Function& newFunction);
    void receiveParameters();
    void generateBlock(std::uint32_t position);
    void generateInstruction(Instruction instruction);
    void finish(codegen::FunctionCode& result);
    void writeEpilogue(std::uint32_t saved);
    [[nodiscard]] bool canJoinNext(Instruction instruction) const;
    // Reports that something is missing. Code generation goes on, but its result is dropped.
    void unsupported(std::string_view what);

    [[nodiscard]] bool checkTypes(Instruction instruction);
    [[nodiscard]] bool isSupported(Type type) const;

    // An `f80` only moves through memory. Calculations with it, `f128` and the short formats have
    // become calls before.
    [[nodiscard]] static bool isLongDouble(Type type)
    {
        return type == Type::floatingPoint(FloatKind::F80);
    }

    // Copies an `f80`.
    void copyLongDouble(const Address& to, const Address& from);
    [[nodiscard]] StorageInfo storageFor(Type type) const;
    [[nodiscard]] unsigned widthOf(Value value) const;

    [[nodiscard]] Type typeOf(Value value) const { return function->type(value); }

    // Values, in fastValues.cpp

    // A pinned register with the value. The caller must not change it.
    Register use(Value value);
    // A pinned register with the value that the caller may change.
    Register take(Value value);
    void takeInto(Register reg, Value value);
    // The value in a register or in its slot, whichever is cheaper.
    RegisterOrMemory operand(Value value);
    // The value of a constant that fits into an instruction. It is extended from its width.
    std::optional<std::int64_t> immediate(Value value, Signedness signedness = Signedness::Signed);
    void loadConstant(Register reg, Value constant);
    void loadAddress(Register reg, Value value);
    // Makes the bits above the width follow from the value.
    void extend(Register reg, unsigned width, Signedness signedness);
    // A register with the extended value. The caller may change it.
    Register takeExtended(Value value, Signedness signedness);
    void takeExtendedInto(Register reg, Value value, Signedness signedness);

    Register newRegister(Type type) { return tracker.allocate(storageFor(type).storage); }

    Register newGeneral() { return tracker.allocate(Storage::General); }

    Register newVector() { return tracker.allocate(Storage::Float); }

    void define(Value result, Register reg);
    void defineResult(Instruction instruction, Register reg, std::size_t index = 0);
    // The address that a pointer value names, for an instruction that accesses memory.
    Address addressOf(Value pointer);
    Address slotAddress(Value slot);
    void copyRegister(Register to, Register from, Width width);
    // A temporary place in the frame that lasts until the end of the function.
    Address scratchMemory();

    // Integers, in fastIntegers.cpp

    void generateBinary(Instruction instruction, Form form, bool isCommutative);
    void generateMultiply(Instruction instruction);
    void generateShift(Instruction instruction);
    void generateRotate(Instruction instruction);
    void generateFunnel(Instruction instruction);
    void loadShiftAmount(Value amount, unsigned width);
    void generateDivision(Instruction instruction);
    void generateOverflow(Instruction instruction);
    void generateCarry(Instruction instruction);
    void generateWideMultiply(Instruction instruction);
    void generateAbs(Instruction instruction);
    void generateMinMax(Instruction instruction);
    void generateCount(Instruction instruction);
    void generatePopCount(Instruction instruction);
    void generateByteSwap(Instruction instruction);
    void generateBitReverse(Instruction instruction);
    void generateExtension(Instruction instruction);
    void generateSelect(Instruction instruction);
    void generateCopy(Instruction instruction);
    void generateTrapIf(Condition condition, lil::TrapReason reason);

    // Writes a comparison whose result is only in the flags.
    FlagTest compare(Instruction comparison);
    FlagTest compareInts(Instruction comparison);
    FlagTest compareFloats(Instruction comparison);
    // Tests a condition value, or writes the comparison that was kept for this moment.
    FlagTest testCondition(Value condition);
    void setFromFlags(Register reg, const FlagTest& test);
    void jumpIf(const FlagTest& test, Label label);

    // Floats, in fastFloats.cpp

    void generateFloatBinary(Instruction instruction, Form form);
    void generateFloatRemainder(Instruction instruction);
    void generateMultiplyAdd(Instruction instruction);
    void generateSquareRoot(Instruction instruction);
    void generateSignChange(Instruction instruction);
    void generateRound(Instruction instruction);
    void generateFloatMinMax(Instruction instruction);
    // left = the smaller or larger number. Changes no other register.
    void writeFloatMinMax(Register left, Register right, Width width, bool isMin, bool numberWins);
    void generateFloatClass(Instruction instruction);
    void generateIntToFloat(Instruction instruction);
    void generateFloatToInt(Instruction instruction);
    void generateFloatConvert(Instruction instruction);
    void generateBitcast(Instruction instruction);
    void loadFloatBits(Register reg, std::uint64_t bits, Width width);

    // Memory, in fastMemory.cpp

    void generateLoad(Instruction instruction);
    void generateStore(Instruction instruction);
    void storeValue(const Address& address, Value value);
    // A register whose low bytes are exactly what memory holds for the value.
    Register useForMemory(Value value);
    void loadFrom(Register reg, const Address& address, Type type);
    void generatePtrAdd(Instruction instruction);
    void generateMemCopy(Instruction instruction);
    void generateMemFill(Instruction instruction);
    void copyBytes(const Address& to, const Address& from, std::uint64_t size, bool mayOverlap);
    void generateStack(Instruction instruction);
    void generatePrefetch(Instruction instruction);
    void generateThreadAddress(Instruction instruction);
    void generateAtomicStore(Instruction instruction);
    void generateAtomicUpdate(Instruction instruction);
    void generateCompareExchange(Instruction instruction);
    [[nodiscard]] Width memoryWidth(Type type) const;

    // Control flow and calls, in fastControl.cpp

    void generateCall(Instruction instruction);
    void generateTailCall(Instruction instruction);
    void loadArguments(const lil::Signature& signature, const CallLayout& layout,
                       std::span<const Value> arguments, std::optional<Value> callee);
    void loadRegisters(std::span<const Register> targets, std::span<const Value> values,
                       std::uint32_t lost);
    void copyStruct(const Address& target, Value source, std::uint64_t size);
    [[nodiscard]] bool checkCall(const lil::Signature& signature, const CallLayout& layout);
    void generateReturn(Instruction instruction);
    void generateBranch(Instruction instruction);
    void generateSwitch(Instruction instruction);
    void generateTrap(lil::TrapReason reason);
    // Gives the parameters of a target their values.
    void writeTargetArguments(Instruction instruction, std::size_t target);
    [[nodiscard]] bool needsArguments(Instruction instruction, std::size_t target) const;
    void jumpToBlock(lil::Block block);

    // A trap that stands after the function, out of the way.
    struct TrapExit
    {
        Label label;
        lil::TrapReason reason;
    };

    struct TailExit
    {
        Label label;
        object::Symbol callee; // Invalid when r11 holds the address.
    };

    // The distances from the start of the table to the code for each case.
    struct JumpTable
    {
        Label label;
        SmallVector<Label, 16> targets;
    };

    CpuFeatures features;
    codegen::CodeBuffer code;
    Encoder encoder{code};
    TrackedMachine machine{encoder};
    codegen::ValueTracker<TrackedMachine> tracker{machine};

    // The function in progress
    const lil::Function* function = nullptr;
    codegen::LivePlan plan;
    std::uint32_t currentPosition = 0;
    Instruction currentInstruction;
    // An operation without code of its own, because the next one includes it.
    Instruction joined;
    CallLayout ownLayout;
    SmallVector<std::int32_t, 8> slotOffsets; // Of the slots, relative to rbp.
    std::int32_t structReturnSlot = 0;
    std::int32_t scratchSlot = 0;
    SmallVector<Label, 32> blockLabels; // By position.
    Label exitLabel;
    bool usesExit = false;
    SmallVector<TrapExit, 8> trapExits;
    SmallVector<TailExit, 2> tailExits;
    SmallVector<JumpTable, 2> jumpTables;
    Register moveScratch = Register::None; // Free for target arguments at the end of a block.
    std::vector<codegen::GenerateError> errors;
};

// The width of the operations that compute with an integer of `bits` bits.
constexpr Width operationWidth(unsigned bits)
{
    return bits <= 32 ? Width::Bits32 : Width::Bits64;
}

// The register width that is exactly as wide, if any.
constexpr std::optional<Width> nativeWidth(unsigned bits)
{
    switch (bits)
    {
    case 8:
        return Width::Bits8;
    case 16:
        return Width::Bits16;
    case 32:
        return Width::Bits32;
    case 64:
        return Width::Bits64;
    default:
        return std::nullopt;
    }
}

constexpr Width floatWidth(lil::Type type)
{
    return type.floatKind() == FloatKind::F64 ? Width::Bits64 : Width::Bits32;
}

} // namespace blitz::x86
