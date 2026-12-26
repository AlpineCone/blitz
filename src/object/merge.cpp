#include "object/merge.hpp"

#include <cstddef>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace blitz::object
{
namespace
{

class Merger
{
public:
    Merger(Object& target, const Object& source)
        : object(target), library(source), newSymbols(source.symbols.size()),
          newSections(source.sections.size())
    {}

    void run()
    {
        std::unordered_map<std::string_view, Symbol> known;
        for (std::size_t index = 0; index < library.symbols.size(); ++index)
        {
            if (library.symbols[index].isDefined())
            {
                known.emplace(library.symbols[index].name, index);
            }
        }
        const std::size_t ownCount = object.symbols.size();
        for (std::size_t index = 0; index < ownCount; ++index)
        {
            if (object.symbols[index].isDefined())
            {
                continue;
            }
            if (const auto found = known.find(object.symbols[index].name); found != known.end())
            {
                newSymbols[found->second.index()] = Symbol(index);
                define(found->second);
            }
        }
        while (!waiting.empty())
        {
            const Section section = waiting.back();
            waiting.pop_back();
            fill(section);
        }
    }

private:
    // The number that a symbol of the library has in the object.
    Symbol symbolFor(Symbol symbol)
    {
        Symbol& number = newSymbols[symbol.index()];
        if (!number.isValid())
        {
            number = Symbol(object.symbols.size());
            object.symbols.emplace_back();
            define(symbol);
        }
        return number;
    }

    void define(Symbol symbol)
    {
        SymbolData data = library.symbols[symbol.index()];
        if (data.isDefined())
        {
            Section& section = newSections[data.section.index()];
            if (!section.isValid())
            {
                section = Section(object.sections.size());
                object.sections.emplace_back();
                waiting.push_back(data.section);
            }
            data.section = section;
        }
        object.symbols[newSymbols[symbol.index()].index()] = std::move(data);
    }

    void fill(Section section)
    {
        SectionData data = library.sections[section.index()];
        if (data.group.isValid())
        {
            data.group = symbolFor(data.group);
        }
        for (Relocation& relocation : data.relocations)
        {
            relocation.symbol = symbolFor(relocation.symbol);
        }
        object.sections[newSections[section.index()].index()] = std::move(data);
    }

    Object& object;
    const Object& library;
    std::vector<Symbol> newSymbols; // For each symbol of the library, once it is needed.
    std::vector<Section> newSections;
    std::vector<Section> waiting; // Sections of the library that still have to be copied.
};

} // namespace

void mergeMissing(Object& object, const Object& library)
{
    Merger(object, library).run();
}

} // namespace blitz::object
