#include "codegen/runtimeFunctions.hpp"

namespace blitz::codegen
{
namespace
{

using lil::Type;

struct Description
{
    std::string_view name;
    SmallVector<Type, 5> parameters = {};
    SmallVector<Type, 2> results = {};
};

constexpr Type Word = Type::integer(64);
constexpr Type Pointer = Type::pointer();
constexpr Type F32 = Type::floatingPoint(FloatKind::F32);
constexpr Type F64 = Type::floatingPoint(FloatKind::F64);

Description describe(RuntimeFunction function)
{
    switch (function)
    {
    case RuntimeFunction::Multiply:
        return {"__blitz_multiply", {Pointer, Pointer, Pointer, Word, Word}, {}};
    case RuntimeFunction::Divide:
        return {"__blitz_divide", {Pointer, Pointer, Pointer, Pointer, Word}, {}};
    case RuntimeFunction::Divide128:
        return {"__blitz_divide128", {Word, Word, Word, Word}, {Word, Word}};
    case RuntimeFunction::Remainder128:
        return {"__blitz_remainder128", {Word, Word, Word, Word}, {Word, Word}};
    case RuntimeFunction::WordsToF32:
        return {"__blitz_wordsToF32", {Pointer, Word}, {F32}};
    case RuntimeFunction::WordsToF64:
        return {"__blitz_wordsToF64", {Pointer, Word}, {F64}};
    case RuntimeFunction::F64ToWords:
        return {"__blitz_f64ToWords", {F64, Pointer, Word}, {}};
    }
    return {};
}

} // namespace

std::string_view runtimeName(RuntimeFunction function)
{
    return describe(function).name;
}

RuntimeSymbols::RuntimeSymbols(lil::Module& module)
{
    for (std::size_t index = 0; index < RuntimeFunctionCount; ++index)
    {
        const Description description = describe(static_cast<RuntimeFunction>(index));
        symbols[index] = module.find(description.name);
        if (!symbols[index].isValid())
        {
            lil::Signature signature;
            for (const Type type : description.parameters)
            {
                signature.parameters.push({.type = type});
            }
            for (const Type type : description.results)
            {
                signature.results.push(type);
            }
            symbols[index] =
                module.addFunction(description.name, signature, lil::Linkage::Export).symbol();
        }
    }
}

} // namespace blitz::codegen
