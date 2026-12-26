#include "blitz/lil/module.hpp"

#include <utility>

namespace blitz::lil
{

Module::Module(const Target& target) : ownTarget(target), ownLayout(target) {}

Symbol Module::addSymbol(std::string_view name, Linkage linkage)
{
    const Name interned = names.intern(name);
    if (symbolByName.size() <= interned.index())
    {
        symbolByName.resize(names.size());
    }
    check(!symbolByName[interned.index()].isValid(), "the module already has this symbol");
    const Symbol symbol(symbols.size());
    symbolByName[interned.index()] = symbol;
    symbols.push_back(
        {.info = {.name = interned, .linkage = linkage}, .function = {}, .global = {}});
    return symbol;
}

Function& Module::addFunction(std::string_view name, const Signature& signature, Linkage linkage)
{
    const Symbol symbol = addSymbol(name, linkage);
    std::unique_ptr<Function>& function = symbols[symbol.index()].function;
    function = std::make_unique<Function>(*this, symbol, signature);
    return *function;
}

Symbol Module::addGlobal(std::string_view name, Global global, Linkage linkage)
{
    const Symbol symbol = addSymbol(name, linkage);
    symbols[symbol.index()].global = std::make_unique<Global>(std::move(global));
    return symbol;
}

Symbol Module::find(std::string_view name) const
{
    const Name interned = names.find(name);
    return interned.isValid() && interned.index() < symbolByName.size()
               ? symbolByName[interned.index()]
               : Symbol();
}

Function* Module::function(Symbol symbol)
{
    return symbols[symbol.index()].function.get();
}

const Function* Module::function(Symbol symbol) const
{
    return symbols[symbol.index()].function.get();
}

Global* Module::global(Symbol symbol)
{
    return symbols[symbol.index()].global.get();
}

const Global* Module::global(Symbol symbol) const
{
    return symbols[symbol.index()].global.get();
}

bool Module::isDeclaration(Symbol symbol) const
{
    const Entry& entry = symbols[symbol.index()];
    return entry.function != nullptr ? entry.function->isDeclaration()
                                     : entry.global->isDeclaration;
}

} // namespace blitz::lil
