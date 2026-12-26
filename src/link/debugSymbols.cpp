#include "link/state.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace blitz::link
{

NameSection::NameSection(std::string sectionName)
    : Chunk(std::move(sectionName), elf::SectionType::Names, 0)
{}

DebugSymbols::DebugSymbols(NameSection& nameSection)
    : Chunk(".symtab", elf::SectionType::Symbols, 0, 8), names(nameSection)
{
    entrySize = sizeof(elf::SymbolEntry);
    linkedTo = &nameSection;
}

namespace
{

// Whether other files would find the symbol. The rest is only interesting inside of its file.
[[nodiscard]] bool isGlobal(const Symbol& symbol, const InputFile& file)
{
    return symbol.index >= file.firstGlobal && (symbol.visibility == elf::Visibility::Default ||
                                                symbol.visibility == elf::Visibility::Protected);
}

[[nodiscard]] bool isWanted(const Symbol& symbol)
{
    return !symbol.name.empty() && symbol.type != elf::SymbolType::Section &&
           (symbol.section == nullptr || symbol.section->isPlaced()) &&
           !symbol.name.starts_with(".L");
}

} // namespace

void DebugSymbols::measure(Link& link)
{
    const std::size_t files = link.objects.size();
    // At the end are the ones that no object defines: from libraries, and from the linker.
    ranges.resize(files * 2 + 1);
    link.inParallel(files, [&](std::size_t position)
    {
        const ObjectFile& file = *link.objects[position];
        for (std::size_t index = 1; index < file.symbols.size(); ++index)
        {
            const Symbol& symbol = *file.symbols[index];
            if (symbol.file == &file && symbol.index == index && isWanted(symbol))
            {
                Range& range = ranges[isGlobal(symbol, file) ? files + position : position];
                range.symbols.push_back(&symbol);
                range.nameSize += symbol.name.size() + 1;
            }
        }
    });
    for (const Symbol* const symbol : link.listedSymbols)
    {
        if (symbol->file != nullptr && symbol->file->isShared)
        {
            ranges.back().symbols.push_back(symbol);
            ranges.back().nameSize += symbol->name.size() + 1;
        }
    }
    std::uint64_t count = 1;
    std::uint64_t nameSize = 1;
    for (std::size_t position = 0; position < ranges.size(); ++position)
    {
        if (position == files)
        {
            info = static_cast<std::uint32_t>(count);
        }
        Range& range = ranges[position];
        range.firstSymbol = count;
        range.firstName = nameSize;
        count += range.symbols.size();
        nameSize += range.nameSize;
    }
    size = count == 1 ? 0 : count * entrySize;
    names.size = nameSize;
}

void DebugSymbols::write(Link& link, std::span<std::uint8_t> output)
{
    const std::span<std::uint8_t> text = link.output.subspan(names.fileOffset, names.size);
    link.inParallel(ranges.size(), [&](std::size_t position)
    {
        const Range& range = ranges[position];
        std::uint64_t place = range.firstName;
        std::uint64_t offset = range.firstSymbol * entrySize;
        for (const Symbol* const symbol : range.symbols)
        {
            const elf::SymbolEntry& original = symbol->file->entries[symbol->index];
            elf::SymbolEntry entry{.name = static_cast<std::uint32_t>(place),
                                   .size = original.size};
            const bool isLocal = position < link.objects.size();
            entry.setInfo(isLocal ? elf::SymbolBinding::Local : original.binding(), symbol->type);
            if (symbol->file->isShared && !symbol->isCopied())
            {
                entry.size = std::uint64_t{0};
                entry.setInfo(original.binding(), symbol->type);
            }
            else
            {
                entry.section = link.sectionNumberOf(*symbol);
                entry.value = symbol->type == elf::SymbolType::ThreadLocal
                                  ? symbol->address() - link.threadSegment.address
                                  : symbol->address();
            }
            std::memcpy(output.data() + offset, &entry, sizeof(entry));
            std::ranges::copy(symbol->name, text.begin() + static_cast<std::ptrdiff_t>(place));
            place += symbol->name.size() + 1;
            offset += entrySize;
        }
    });
}

} // namespace blitz::link
