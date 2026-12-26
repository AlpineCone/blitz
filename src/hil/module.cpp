#include "blitz/hil/module.hpp"

#include <utility>

namespace blitz::hil
{

Module::Module(const Target& forTarget) : target(forTarget), layout(forTarget) {}

Symbol Module::addFunction(const SymbolInfo& info, Type type)
{
    check(types.kind(type) == TypeKind::Function, "a function needs a function type");
    return add({.info = info,
                .function = std::make_unique<Function>(Function{.type = type}),
                .global = nullptr});
}

Symbol Module::addGlobal(const SymbolInfo& info, Type type)
{
    return add({.info = info,
                .function = nullptr,
                .global = std::make_unique<Global>(Global{.type = type})});
}

Symbol Module::add(Entry entry)
{
    const Symbol symbol(entries.size());
    const bool isNew = symbolByName.insert(entry.info.name, symbol).inserted;
    check(isNew, "the module already has a symbol with this name");
    entries.push_back(std::move(entry));
    return symbol;
}

Symbol Module::find(std::string_view symbolName) const
{
    const Name name = names.find(symbolName);
    const Symbol* symbol = name.isValid() ? symbolByName.find(name) : nullptr;
    return symbol != nullptr ? *symbol : Symbol();
}

Type Module::findType(std::string_view typeName) const
{
    for (; typesSeen < types.size(); ++typesSeen)
    {
        const Type type(typesSeen);
        if (types.isNamed(type))
        {
            typeByName.insert(types.name(type), type);
        }
    }
    const Name name = names.find(typeName);
    const Type* type = name.isValid() ? typeByName.find(name) : nullptr;
    return type != nullptr ? *type : Type();
}

} // namespace blitz::hil
