#pragma once

#include "backend/x86/instruction.hpp"
#include "blitz/base/handle.hpp"
#include "blitz/base/smallVector.hpp"
#include "codegen/codeBuffer.hpp"

#include <cstddef>
#include <cstdint>

namespace blitz::x86
{

// A place in memory: base + index * scale + displacement, or a symbol plus a displacement.
struct Address
{
    Register base = Register::None;
    Register index = Register::None; // Not rsp.
    std::uint8_t scaleLog2 = 0;
    std::int32_t displacement = 0;
    object::Symbol symbol = {}; // When valid, there is no base and no index.
    object::RelocationKind relocation = object::RelocationKind::Relative32;

    static Address of(object::Symbol symbol, std::int32_t offset = 0)
    {
        return {.displacement = offset, .symbol = symbol};
    }

    [[nodiscard]] Address plus(std::int32_t offset) const
    {
        Address result = *this;
        result.displacement += offset;
        return result;
    }
};

// The operand that can be a register or memory.
struct RegisterOrMemory
{
    RegisterOrMemory(Register number) : direct(number) {}

    RegisterOrMemory(const Address& place) : address(place) {}

    [[nodiscard]] bool isRegister() const { return direct != Register::None; }

    Register direct = Register::None;
    Address address = {};
};

using Label = Handle<struct LabelTag>;

// A jump over a few instructions whose end is not known yet.
struct ShortJump
{
    std::uint32_t position;
};

// Writes machine instructions. The caller picks a valid form; the encoder chooses the shortest
// way to write it.
class Encoder
{
public:
    explicit Encoder(codegen::CodeBuffer& buffer) : code(buffer) {}

    // Each function takes the operands of one pattern, with the destination first.
    void emit(Form form, Width width = Width::Bits32);
    void emit(Form form, Width width, const RegisterOrMemory& rm);
    void emit(Form form, Width width, Register reg, const RegisterOrMemory& rm);
    void emitStore(Form form, Width width, const RegisterOrMemory& rm, Register reg);
    void emitImmediate(Form form, Width width, const RegisterOrMemory& rm, std::int64_t value);
    void emitImmediate(Form form, Width width, Register reg, const RegisterOrMemory& rm,
                       std::int64_t value);
    // The instruction becomes atomic.
    void emitLocked(Form form, Width width, const RegisterOrMemory& rm, Register reg);
    void emitLocked(Form form, Width width, const RegisterOrMemory& rm);
    void multiplyAdd(Width width, Register target, Register left, const RegisterOrMemory& right);

    void moveIf(Condition condition, Width width, Register reg, const RegisterOrMemory& rm);
    void setIf(Condition condition, const RegisterOrMemory& rm);
    // Uses the shortest instruction. Keeps the flags.
    void loadConstant(Register reg, std::uint64_t value);

    Label newLabel();
    // Places the label at the current position.
    void bind(Label label);
    void jump(Label label);
    void loadLabelAddress(Register reg, Label label);
    // Writes the distance from one label to another. Both must have a place.
    void writeTableEntry(Label from, Label to);
    void jumpIf(Condition condition, Label label);
    [[nodiscard]] ShortJump jumpShort();
    [[nodiscard]] ShortJump jumpShortIf(Condition condition);
    void bind(ShortJump jump);
    void call(object::Symbol symbol);
    // The address where the thread-local variables of the current thread end.
    void loadThreadPointer(Register reg);
    void addThreadOffset(Register reg, object::Symbol symbol);
    void jump(object::Symbol symbol);

    [[nodiscard]] std::size_t position() const { return code.size(); }

    [[nodiscard]] std::uint32_t position(Label label) const { return labels[label.index()].place; }

    // Forgets the labels. The buffer is cleared separately.
    void clear() { labels.clear(); }

private:
    static constexpr std::uint32_t unplaced = 0xffffffff;

    struct LabelData
    {
        std::uint32_t place = unplaced;
        // The last jump that waits for the label. Its distance field names the one before.
        std::uint32_t lastJump = unplaced;
    };

    std::uint8_t* writeRm(std::uint8_t* out, unsigned reg, const RegisterOrMemory& rm,
                          unsigned immediateSize);
    std::uint8_t* writeStart(std::uint8_t* out, const FormInfo& info, Width width, unsigned reg,
                             const RegisterOrMemory& rm, std::uint8_t opcode, bool needsRex);
    void write(Form form, Width width, unsigned reg, const RegisterOrMemory& rm, std::int64_t value,
               std::uint8_t opcodeOffset = 0);
    void writeDistance(Label label);
    void branchToSymbol(std::uint8_t opcode, object::Symbol symbol);

    codegen::CodeBuffer& code;
    SmallVector<LabelData, 16> labels;
};

} // namespace blitz::x86
