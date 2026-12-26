#pragma once

#include <cstdint>

namespace blitz::x86
{

// General registers come first, then vector registers. The low four bits are the number that
// instructions use.
enum class Register : std::uint8_t
{
    Rax,
    Rcx,
    Rdx,
    Rbx,
    Rsp,
    Rbp,
    Rsi,
    Rdi,
    R8,
    R9,
    R10,
    R11,
    R12,
    R13,
    R14,
    R15,
    Xmm0,
    Xmm1,
    Xmm2,
    Xmm3,
    Xmm4,
    Xmm5,
    Xmm6,
    Xmm7,
    Xmm8,
    Xmm9,
    Xmm10,
    Xmm11,
    Xmm12,
    Xmm13,
    Xmm14,
    Xmm15,
    None
};

inline constexpr unsigned RegisterCount = 32;

constexpr unsigned encoding(Register number)
{
    return static_cast<unsigned>(number) & 15;
}

constexpr bool isVector(Register number)
{
    return number >= Register::Xmm0 && number <= Register::Xmm15;
}

// How many bits of a register or of memory an instruction uses. For floating-point
// instructions, 32 means single and 64 means double precision.
enum class Width : std::uint8_t
{
    Bits8,
    Bits16,
    Bits32,
    Bits64
};

constexpr unsigned bitCount(Width width)
{
    return 8U << static_cast<unsigned>(width);
}

// The conditions of jumps, `setcc` and `cmovcc`, with their numbers in the machine code.
enum class Condition : std::uint8_t
{
    Overflow,
    NoOverflow,
    Below, // Unsigned, and the carry flag.
    AboveEqual,
    Equal,
    NotEqual,
    BelowEqual,
    Above,
    Negative,
    NotNegative,
    Parity, // After a floating-point comparison: an operand was NaN.
    NoParity,
    Less, // Signed.
    GreaterEqual,
    LessEqual,
    Greater
};

constexpr Condition negate(Condition condition)
{
    return static_cast<Condition>(static_cast<unsigned>(condition) ^ 1);
}

} // namespace blitz::x86
