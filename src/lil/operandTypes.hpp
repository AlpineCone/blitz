#pragma once

#include "blitz/lil/function.hpp"

#include <cstddef>
#include <cstdint>

namespace blitz::lil
{

// The type that an operand must have, or an invalid type when the operation leaves it open.
[[nodiscard]] Type expectedOperandType(const Function& function, Instruction instruction,
                                       std::size_t index);

// The type that argument `index` of a call must have. Invalid for extra variadic arguments.
[[nodiscard]] Type argumentType(const Signature& signature, std::size_t index);

// How many leading parameters of a target the instruction provides itself. An invoke gives its
// results to the normal target and the exception to the other.
[[nodiscard]] std::size_t implicitArgumentCount(const Function& function, Instruction instruction,
                                                std::size_t target);

// The alignment that a memory operation has when the text form states none.
[[nodiscard]] std::uint64_t defaultAlignment(const InstructionInfo& info, const DataLayout& layout);

[[nodiscard]] constexpr bool isIndirectCall(Opcode opcode)
{
    return opcode == Opcode::CallIndirect || opcode == Opcode::TailCallIndirect ||
           opcode == Opcode::InvokeIndirect;
}

[[nodiscard]] constexpr bool isInvoke(Opcode opcode)
{
    return opcode == Opcode::Invoke || opcode == Opcode::InvokeIndirect;
}

[[nodiscard]] constexpr bool isCall(Opcode opcode)
{
    return opcode == Opcode::Call || opcode == Opcode::TailCall || opcode == Opcode::Invoke ||
           isIndirectCall(opcode);
}

} // namespace blitz::lil
