#include "blitz/hil/module.hpp"

#include <algorithm>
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

bool Module::canBeZero(Type type) const
{
    switch (types.kind(type))
    {
    case TypeKind::Pointer:
        return types.pointerOptions(type).isNullable;
    case TypeKind::Function:
        return false;
    case TypeKind::Array:
        return types.count(type) == 0 || canBeZero(types.element(type));
    case TypeKind::Vector:
    case TypeKind::ErrorResult:
        return canBeZero(types.element(type));
    case TypeKind::Tuple:
        return std::ranges::all_of(types.members(type),
                                   [&](Type member) { return canBeZero(member); });
    case TypeKind::Struct:
        return std::ranges::all_of(types.fields(type),
                                   [&](const Field& field) { return canBeZero(field.type); });
    case TypeKind::Variant:
        return canBeZero(types.variantCases(type)[0].payload);
    default:
        return true;
    }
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

std::uint32_t Module::depth() const
{
    std::uint32_t deepest = 0;
    for (const Entry& entry : entries)
    {
        const Body& body = entry.function != nullptr ? entry.function->body : entry.global->body;
        deepest = std::max(deepest, body.depth());
    }
    return deepest;
}

} // namespace blitz::hil
