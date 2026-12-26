#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/hashMap.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/lil/module.hpp"
#include "hil/callInterface.hpp"
#include "hil/shapes.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace blitz::hil
{

// An address in the initial value of a global: of a symbol, or of the text of a literal.
struct InitialAddress
{
    std::uint64_t offset = 0;
    std::variant<Symbol, Name> target;
    std::int64_t addend = 0;
};

// The initial value of a global.
struct InitialValue
{
    std::vector<std::uint8_t> bytes = {};
    std::vector<InitialAddress> addresses = {};
};

// Makes the LIL module, and holds what the functions share.
class ModuleLowering
{
public:
    // `values` holds one item for each symbol. Empty ones are zero.
    ModuleLowering(const Module& source, const std::vector<InitialValue>& values,
                   Diagnostics& sink);

    // Declares all symbols. With `isEvaluation`, the program only runs at compile time, so
    // constants can still be written.
    void declareSymbols(bool isEvaluation);
    void lowerFunction(Symbol symbol);
    // Adds a function that computes and stores the initial value of a global.
    lil::Symbol addInitializer(Symbol global);

    [[nodiscard]] lil::Symbol symbolOf(Symbol symbol) const { return symbols[symbol.index()]; }

    // Whether the function follows the C convention, because others may call it.
    [[nodiscard]] bool usesC(Symbol function) const;
    // The global that holds the bytes of a literal.
    lil::Symbol textSymbol(Name content);

    template <typename Visit>
    void forEachText(const Visit& visit) const
    {
        for (const auto& [content, symbol] : texts)
        {
            visit(content, symbol);
        }
    }

    // Reports something that the language has but that cannot be translated yet.
    void unsupported(SourceLocation location, std::string_view what);

    const Module& module;
    std::unique_ptr<lil::Module> result;
    Shapes shapes;
    Diagnostics& diagnostics;

private:
    void findAddressTaken();
    void declareGlobal(Symbol symbol, bool isEvaluation);

    const std::vector<InitialValue>& initialValues;
    std::vector<lil::Symbol> symbols;
    std::vector<bool> addressTaken;
    HashMap<Name, lil::Symbol> texts;
};

// Computes the initial values of all globals, by running code where that is needed. Returns
// nothing after reporting an error.
[[nodiscard]] std::optional<std::vector<InitialValue>> computeInitialValues(const Module& module,
                                                                            Diagnostics& sink);

} // namespace blitz::hil
