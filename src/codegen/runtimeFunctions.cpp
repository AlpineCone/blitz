#include "codegen/runtimeFunctions.hpp"

namespace blitz::codegen
{
namespace
{

using lil::Type;

struct Description
{
    std::string_view name;
    // `w` for a word, `f` for the two words of a float, and `p` for a pointer.
    std::string_view parameters;
    std::string_view results; // The same, and `b` for a condition.
};

constexpr std::array<Description, RuntimeFunctionCount> Descriptions = {{
    {"__blitz_multiply", "pppww", ""},
    {"__blitz_divide", "ppppw", ""},
    {"__blitz_divide128", "ff", "f"},
    {"__blitz_remainder128", "ff", "f"},
    {"__blitz_floatAdd", "wff", "f"},
    {"__blitz_floatMultiply", "wff", "f"},
    {"__blitz_floatDivide", "wff", "f"},
    {"__blitz_floatRemainder", "wff", "f"},
    {"__blitz_floatMultiplyAdd", "wp", "f"},
    {"__blitz_floatSquareRoot", "wf", "f"},
    {"__blitz_floatRound", "wfw", "f"},
    {"__blitz_floatCompare", "wff", "w"},
    {"__blitz_floatLimit", "wffww", "f"},
    {"__blitz_floatConvert", "wwf", "f"},
    {"__blitz_floatClass", "wf", "w"},
    {"__blitz_floatFromWords", "wpww", "f"},
    {"__blitz_floatToWords", "wfpww", "b"},
}};

SmallVector<Type, 8> typesFrom(std::string_view letters)
{
    SmallVector<Type, 8> types;
    for (const char letter : letters)
    {
        types.push(letter == 'p'   ? Type::pointer()
                   : letter == 'b' ? Type::boolean()
                                   : Type::integer(64));
        if (letter == 'f')
        {
            types.push(Type::integer(64));
        }
    }
    return types;
}

} // namespace

std::string_view runtimeName(RuntimeFunction function)
{
    return Descriptions[static_cast<std::size_t>(function)].name;
}

RuntimeSymbols::RuntimeSymbols(lil::Module& module)
{
    for (std::size_t index = 0; index < RuntimeFunctionCount; ++index)
    {
        const Description& description = Descriptions[index];
        symbols[index] = module.find(description.name);
        if (!symbols[index].isValid())
        {
            lil::Signature signature;
            for (const Type type : typesFrom(description.parameters))
            {
                signature.parameters.push({.type = type});
            }
            signature.results.append(typesFrom(description.results));
            symbols[index] =
                module.addFunction(description.name, signature, lil::Linkage::Export).symbol();
        }
    }
}

} // namespace blitz::codegen
