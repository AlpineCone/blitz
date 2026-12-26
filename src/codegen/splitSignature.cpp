#include "codegen/splitSignature.hpp"

#include "codegen/floatMath.hpp"

#include <algorithm>
#include <bit>

namespace blitz::codegen
{

using lil::CallingConvention;
using lil::PassKind;
using lil::Type;

namespace
{

// More results than this travel in memory. Every supported processor has enough registers.
constexpr std::size_t MostResults = 8;

std::size_t countFloats(const SmallVector<Type, 8>& types)
{
    return static_cast<std::size_t>(
        std::ranges::count_if(types, [](Type type) { return type.isFloat(); }));
}

// The form of values that C passes in one register. Everything that C does not have is up to us.
Passing registerForm(Type type)
{
    if (isSoftFloat(type) && !type.isVector())
    {
        return {.form = PassForm::Whole, .whole = type};
    }
    if (!type.isVector() || type.isScalable() || type.holdsPointers())
    {
        return {};
    }
    const std::uint32_t lane = type.elementBits(64);
    if (lane < 8 || lane > 64 || !std::has_single_bit(lane) || (type.laneCount() == 1 && lane < 64))
    {
        return {};
    }
    if (type.laneCount() == 1 && type.holdsFloats())
    {
        return {.form = PassForm::Memory}; // An exception that C compilers make.
    }
    switch (std::uint64_t{lane} * type.laneCount())
    {
    case 32:
        return {.form = PassForm::Whole, .whole = Type::integer(32)};
    case 64:
        return {.form = PassForm::Whole, .whole = Type::floatingPoint(FloatKind::F64)};
    case 128:
        return {.form = PassForm::Whole, .whole = Type::floatingPoint(FloatKind::F128)};
    case 256:
    case 512:
        // This holds for programs that do not require larger registers.
        return {.form = PassForm::Memory};
    default:
        return {};
    }
}

} // namespace

bool isSplit(Type type)
{
    return type.isVector() || isSoftFloat(type) || (type.isInt() && type.intWidth() > 64);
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
        const std::uint32_t width =
            element.isFloat() ? bitsType(element).intWidth() : element.intWidth();
        for (std::size_t index = 0; index < WordMath::wordCount(width); ++index)
        {
            types.push(WordMath::wordType(width, index));
        }
    }
    return types;
}

ArgumentCounter::ArgumentCounter(const Target& target)
    : arch(target.arch), generalLeft(target.arch == Arch::X86_64 ? 6 : 8), vectorLeft(8)
{}

bool ArgumentCounter::take(const SmallVector<Type, 8>& parts)
{
    const std::size_t floats = countFloats(parts);
    if (floats > vectorLeft || parts.size() - floats > generalLeft)
    {
        return false;
    }
    vectorLeft -= floats;
    generalLeft -= parts.size() - floats;
    return true;
}

Passing ArgumentCounter::next(Type type)
{
    const Passing passing = registerForm(type);
    if (passing.form == PassForm::Whole)
    {
        // A `long double` of x86 never uses the registers that are counted here.
        if (arch != Arch::X86_64 || type != Type::floatingPoint(FloatKind::F80))
        {
            take({passing.whole});
        }
        return passing;
    }
    if (type.isInt() && type.intWidth() > 128)
    {
        return {.form = PassForm::Memory};
    }
    if (passing.form == PassForm::Parts && !take(partTypes(type)) && type.isInt() && isSplit(type))
    {
        return {.form = PassForm::Memory};
    }
    return passing;
}

SplitSignature splitSignature(const lil::Signature& signature, const Target& target)
{
    SplitSignature split;
    split.signature = signature;
    split.signature.parameters.clear();
    split.signature.results.clear();
    const bool isC = signature.convention != CallingConvention::Auto;
    const DataLayout layout(target);

    SmallVector<Type, 8> results;
    bool hasSplitResult = false;
    MemoryLayout memory = {0, 8};
    for (const Type type : signature.results)
    {
        Passing passing = isC ? registerForm(type) : Passing();
        if (isC && type.isInt() && type.intWidth() > 128)
        {
            passing.form = PassForm::Memory;
        }
        split.hasResultsInMemory |= passing.form == PassForm::Memory;
        split.results.push(passing);
        hasSplitResult |= isSplit(type);
        results.append(passing.form == PassForm::Whole ? SmallVector<Type, 8>{passing.whole}
                                                       : partTypes(type));
        const MemoryLayout own = lil::memoryLayout(type, layout);
        memory.size = alignTo(memory.size, own.alignment) + own.size;
        memory.alignment = std::max(memory.alignment, own.alignment);
    }
    split.resultSize = memory.size;
    const std::size_t floats = countFloats(results);
    split.hasResultsInMemory |=
        hasSplitResult && (floats > MostResults || results.size() - floats > MostResults ||
                           std::ranges::count(results, Type::floatingPoint(FloatKind::F80)) > 1);
    ArgumentCounter registers(target);
    if (split.hasResultsInMemory)
    {
        split.signature.parameters.push({.type = Type::pointer(),
                                         .pass = PassKind::StructReturn,
                                         .alignment = static_cast<std::uint32_t>(memory.alignment),
                                         .size = memory.size});
        registers.take({Type::pointer()});
    }
    else
    {
        split.signature.results.append(results);
    }

    for (const lil::Parameter& parameter : signature.parameters)
    {
        const Passing passing =
            isC && parameter.pass != PassKind::ByValue ? registers.next(parameter.type) : Passing();
        split.parameters.push(passing);
        if (!isSplit(parameter.type))
        {
            split.signature.parameters.push(parameter);
        }
        else if (passing.form == PassForm::Whole)
        {
            split.signature.parameters.push({.type = passing.whole});
        }
        else if (passing.form == PassForm::Memory)
        {
            const MemoryLayout own = lil::memoryLayout(parameter.type, layout);
            split.signature.parameters.push(
                {.type = Type::pointer(),
                 .pass = PassKind::ByValue,
                 .alignment = static_cast<std::uint32_t>(std::max<std::uint64_t>(own.alignment, 8)),
                 .size = own.size});
        }
        else
        {
            for (const Type part : partTypes(parameter.type))
            {
                split.signature.parameters.push({.type = part});
            }
        }
    }
    return split;
}

} // namespace blitz::codegen
