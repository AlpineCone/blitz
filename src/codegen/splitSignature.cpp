#include "codegen/splitSignature.hpp"

#include "codegen/wordMath.hpp"

#include <algorithm>

namespace blitz::codegen
{

using lil::CallingConvention;
using lil::PassKind;
using lil::Type;

namespace
{

// More results than this travel in memory. Every supported processor has enough registers.
constexpr std::size_t MostResults = 8;
constexpr std::uint32_t PartSize = 8;

bool fitsRegisters(const SmallVector<Type, 8>& types)
{
    const auto floats = static_cast<std::size_t>(
        std::ranges::count_if(types, [](Type type) { return type.isFloat(); }));
    return floats <= MostResults && types.size() - floats <= MostResults;
}

} // namespace

bool isSplit(Type type)
{
    return type.isVector() || (type.isInt() && type.intWidth() > 64);
}

SmallVector<Type, 8> partTypes(Type type)
{
    SmallVector<Type, 8> types;
    const Type element = type.element();
    for (std::uint32_t lane = 0; lane < type.laneCount(); ++lane)
    {
        if (!isSplit(element))
        {
            types.push(element);
            continue;
        }
        const std::uint32_t width = element.intWidth();
        for (std::size_t index = 0; index < WordMath::wordCount(width); ++index)
        {
            types.push(WordMath::wordType(width, index));
        }
    }
    return types;
}

ArgumentCounter::ArgumentCounter(const Target& target)
    : generalLeft(target.arch == Arch::X86_64 ? 6 : 8), vectorLeft(8)
{}

bool ArgumentCounter::take(const SmallVector<Type, 8>& parts)
{
    const auto floats = static_cast<std::size_t>(
        std::ranges::count_if(parts, [](Type type) { return type.isFloat(); }));
    if (floats > vectorLeft || parts.size() - floats > generalLeft)
    {
        return false;
    }
    vectorLeft -= floats;
    generalLeft -= parts.size() - floats;
    return true;
}

SplitSignature splitSignature(const lil::Signature& signature, const Target& target)
{
    SplitSignature split;
    split.signature = signature;
    split.signature.parameters.clear();
    split.signature.results.clear();
    const bool isC = signature.convention != CallingConvention::Auto;
    const auto refuseVector = [&](Type type)
    {
        if (isC && type.isVector())
        {
            split.unsupported = type;
        }
    };

    SmallVector<Type, 8> results;
    bool hasSplitResult = false;
    for (const Type result : signature.results)
    {
        refuseVector(result);
        hasSplitResult |= isSplit(result);
        results.append(partTypes(result));
        // C returns everything larger than two words in memory.
        split.hasResultsInMemory |= isC && result.isInt() && result.intWidth() > 128;
    }
    split.hasResultsInMemory |= hasSplitResult && !fitsRegisters(results);
    ArgumentCounter registers(target);
    if (split.hasResultsInMemory)
    {
        const Type address = Type::pointer();
        split.signature.parameters.push({.type = address,
                                         .pass = PassKind::StructReturn,
                                         .alignment = PartSize,
                                         .size = results.size() * PartSize});
        registers.take({address});
    }
    else
    {
        split.signature.results.append(results);
    }

    for (const lil::Parameter& parameter : signature.parameters)
    {
        refuseVector(parameter.type);
        const SmallVector<Type, 8> parts = partTypes(parameter.type);
        const bool isStruct = parameter.pass == PassKind::ByValue;
        const bool isTooWide = parameter.type.isInt() && parameter.type.intWidth() > 128;
        const bool isInRegisters = !isStruct && !isTooWide && registers.take(parts);
        split.isInMemory.push(isC && isSplit(parameter.type) && !isInRegisters);
        if (split.isInMemory.back())
        {
            split.signature.parameters.push(
                {.type = Type::pointer(),
                 .pass = PassKind::ByValue,
                 .alignment = parameter.type.isInt() && parameter.type.intWidth() == 128 ? 16U : 8U,
                 .size = parts.size() * PartSize});
        }
        else if (isSplit(parameter.type))
        {
            for (const Type part : parts)
            {
                split.signature.parameters.push({.type = part});
            }
        }
        else
        {
            split.signature.parameters.push(parameter);
        }
    }
    return split;
}

} // namespace blitz::codegen
