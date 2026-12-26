#include "link/symbol.hpp"

#include "link/outputSection.hpp"

namespace blitz::link
{

std::uint64_t Symbol::address() const
{
    if (piece != nullptr)
    {
        return piece->address() + value;
    }
    if (copy != nullptr)
    {
        return copy->address + value;
    }
    return section != nullptr ? section->address() + value : value;
}

Symbol* SymbolTable::intern(std::string_view name, std::uint64_t hash)
{
    Part& part = parts[partOf(hash)];
    const std::scoped_lock lock(part.mutex);
    const std::uint32_t known = part.index.find(hash, [&](std::uint32_t position)
    { return part.symbols[position]->name == name; });
    if (known != HashIndex::notFound)
    {
        return part.symbols[known];
    }
    auto* const symbol = part.arena.create<Symbol>();
    symbol->name = name;
    part.index.insert(hash, static_cast<std::uint32_t>(part.symbols.size()),
                      [&](std::uint32_t position)
    { return hashValue(part.symbols[position]->name); });
    part.symbols.push_back(symbol);
    return symbol;
}

Symbol* SymbolTable::find(std::string_view name)
{
    const std::uint64_t hash = hashValue(name);
    Part& part = parts[partOf(hash)];
    const std::scoped_lock lock(part.mutex);
    const std::uint32_t known = part.index.find(hash, [&](std::uint32_t position)
    { return part.symbols[position]->name == name; });
    return known == HashIndex::notFound ? nullptr : part.symbols[known];
}

} // namespace blitz::link
