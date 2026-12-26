#include "lil/operandTypes.hpp"

#include <span>

namespace blitz::lil
{

Type argumentType(const Signature& signature, std::size_t index)
{
    return index < signature.parameters.size() ? signature.parameters[index].type : Type();
}

std::size_t implicitArgumentCount(const Function& function, Instruction instruction,
                                  std::size_t target)
{
    if (!isInvoke(function.opcode(instruction)))
    {
        return 0;
    }
    return target == 0 ? function.calleeSignature(instruction).results.size() : 1;
}

Type expectedOperandType(const Function& function, Instruction instruction, std::size_t index)
{
    const InstructionInfo& info = function.info(instruction);
    const OperationInfo& operation = operationInfo(info.opcode);
    if (!operation.has(Trait::Variable))
    {
        return index < operation.operandCount()
                   ? typeForRule(operation.operands[index], info.type, function.pointerBits())
                   : Type();
    }

    // The arguments of the targets stand at the end.
    const std::span<const BlockTarget> targets = function.targets(instruction);
    std::size_t ownOperands = function.operands(instruction).size();
    for (const BlockTarget& target : targets)
    {
        ownOperands -= target.argumentCount;
    }
    if (index >= ownOperands)
    {
        std::size_t position = index - ownOperands;
        std::size_t target = 0;
        while (position >= targets[target].argumentCount)
        {
            position -= targets[target++].argumentCount;
        }
        position += implicitArgumentCount(function, instruction, target);
        const std::span<const Value> parameters = function.parameters(targets[target].block);
        return position < parameters.size() ? function.type(parameters[position]) : Type();
    }
    if (isCall(info.opcode))
    {
        const std::size_t callee = isIndirectCall(info.opcode) ? 1 : 0;
        return index < callee ? Type()
                              : argumentType(function.calleeSignature(instruction), index - callee);
    }
    switch (info.opcode)
    {
    case Opcode::Branch:
        return Type::boolean();
    case Opcode::Switch:
        return info.type;
    case Opcode::Return:
        return index < function.signature().results.size() ? function.signature().results[index]
                                                           : Type();
    default:
        return {};
    }
}

std::uint64_t defaultAlignment(const InstructionInfo& info, const DataLayout& layout)
{
    switch (info.opcode)
    {
    case Opcode::LoadMasked:
    case Opcode::StoreMasked:
    case Opcode::LoadGather:
    case Opcode::StoreScatter:
        return memoryLayout(info.type.element(), layout).alignment;
    default:
        return memoryLayout(info.type, layout).alignment;
    }
}

} // namespace blitz::lil
