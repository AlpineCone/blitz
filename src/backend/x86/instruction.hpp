#pragma once

#include "backend/x86/register.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace blitz::x86
{

// Every machine instruction that Blitz can write, in one form per operand pattern. Names end
// with the operands where an instruction has several forms: `RmReg` writes to a register or
// memory and reads a register, and `RegRm` is the other direction. The table in instruction.cpp
// describes each one.
enum class Form : std::uint8_t
{
    // Integers
    AddRmReg,
    AddRegRm,
    AddRmImm,
    OrRmReg,
    OrRegRm,
    OrRmImm,
    AdcRmReg,
    AdcRegRm,
    AdcRmImm,
    SbbRmReg,
    SbbRegRm,
    SbbRmImm,
    AndRmReg,
    AndRegRm,
    AndRmImm,
    SubRmReg,
    SubRegRm,
    SubRmImm,
    XorRmReg,
    XorRegRm,
    XorRmImm,
    CmpRmReg,
    CmpRegRm,
    CmpRmImm,
    TestRmReg,
    TestRmImm,
    MovRmReg,
    MovRegRm,
    MovRmImm,
    MovRegImm,   // Clears the high half for 32 bits.
    MovRegImm64, // The only instruction with an immediate of 8 bytes.
    MovzxRegRm8,
    MovzxRegRm16,
    MovsxRegRm8,
    MovsxRegRm16,
    MovsxdRegRm32,
    Lea,
    XchgRmReg,
    XaddRmReg,
    CmpxchgRmReg,
    Cmpxchg16b,
    Not,
    Neg,
    Mul,  // rdx:rax = rax * operand
    Imul, // The same for signed numbers.
    Div,  // rax = rdx:rax / operand, rdx = remainder
    Idiv,
    ImulRegRm,
    ImulRegRmImm,
    SignExtendRax, // Fills rdx with the sign of rax.
    RolCl,
    RolImm,
    RorCl,
    RorImm,
    ShlCl,
    ShlImm,
    ShrCl,
    ShrImm,
    SarCl,
    SarImm,
    ShldCl,
    ShldImm,
    ShrdCl,
    ShrdImm,
    Bsf,
    Bsr,
    Tzcnt,
    Lzcnt,
    Popcnt,
    Bswap,
    BtRmImm,
    BtsRmImm,
    BtrRmImm,
    BtcRmImm,
    Cmovcc,
    Setcc,

    // Control flow and system
    Push,
    Pop,
    PushRm,
    PopRm,
    CallRm,
    JmpRm,
    Ret,
    Leave,
    Ud1,
    Ud2,
    Syscall,
    Cld,
    Std,
    RepMovsb,
    RepStosb,
    Mfence,
    PrefetchT0,
    PrefetchW,

    // Floating point and vectors
    FloatLoad, // `movss` or `movsd`. From memory it clears the rest of the register.
    FloatStore,
    MovapsRegRm,
    MovapsRmReg,
    MovupsRegRm,
    MovupsRmReg,
    MovToVector, // `movd` or `movq` from a general register or memory.
    MovFromVector,
    FloatAdd,
    FloatSub,
    FloatMul,
    FloatDiv,
    FloatMin,
    FloatMax,
    FloatSqrt,
    FloatCompare, // `ucomiss` or `ucomisd`
    FloatConvert, // From the given width to the other one.
    FloatRound,   // Needs SSE4.1.
    FloatMulAdd,  // reg += b * c. Needs FMA.
    IntToSingle,  // The width is that of the integer.
    IntToDouble,
    SingleToInt, // Rounds toward zero.
    DoubleToInt,
    Andps,
    Andnps,
    Orps,
    Xorps,

    // x87, for what SSE lacks
    X87LoadSingle,
    X87LoadDouble,
    X87LoadExtended,
    X87AddSingle,   // Adds to the top of the stack.
    X87StoreSingle, // These store and pop.
    X87StoreDouble,
    X87StoreExtended,
    X87LoadControl,
    X87StoreControl,
    X87StatusToAx,
    X87Remainder, // `fprem`
    X87Round,     // `frndint`
    X87Pop        // `fstp st(0)`
};

inline constexpr std::size_t FormCount = static_cast<std::size_t>(Form::X87Pop) + 1;

// The operands of a form and where the machine code holds them.
enum class Pattern : std::uint8_t
{
    None,
    Rm,    // One register or memory operand.
    RmReg, // Destination first, as in every pattern.
    RegRm,
    RmImm,
    RegRmImm,
    RmRegImm,
    RegVexRm, // The second operand is in the VEX prefix.
    Reg,      // The register is part of the opcode.
    RegImm
};

enum class Prefix : std::uint8_t
{
    None,
    P66,
    PF3,
    PF2,
    FloatScalar, // F3 for single and F2 for double precision.
    FloatPacked  // None for single and 66 for double precision.
};

enum class OpcodeMap : std::uint8_t
{
    One, // The opcode alone.
    M0F, // 0F before the opcode.
    M0F38,
    M0F3A
};

// How an instruction states its width.
enum class WidthRule : std::uint8_t
{
    Fixed, // It has only one.
    Any,   // 8 bits with the given opcode, and the others with the next opcode.
    Wide,  // 16, 32 or 64 bits.
    RexW,  // 32 or 64 bits.
    Float  // The prefix tells.
};

enum class ImmediateKind : std::uint8_t
{
    None,
    Byte,
    Shortest, // One byte if the number fits, otherwise like `Full`. The opcode tells which.
    Full,     // As wide as the operands, up to 4 bytes with an extended sign.
    Eight
};

struct FormInfo
{
    Form form;
    std::string_view name; // With `cc` where the condition goes.
    Pattern pattern;
    std::uint8_t opcode;
    OpcodeMap map = OpcodeMap::One;
    Prefix prefix = Prefix::None;
    WidthRule widthRule = WidthRule::Fixed;
    ImmediateKind immediate = ImmediateKind::None;
    std::uint8_t digit = 0xff; // The fixed value of the register field, if any.
    std::uint8_t lastByte = 0; // Follows the opcode of forms without operands, unless zero.
    std::uint8_t rmWidth = 0;  // The bits of the `rm` operand if they differ from the width.
    bool vectorReg = false;    // The register operand is a vector register.
    bool vectorRm = false;     // The `rm` operand is one, unless it is memory.
};

[[nodiscard]] const FormInfo& formInfo(Form form);

} // namespace blitz::x86
