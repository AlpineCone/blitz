#include "object/elf.hpp"

#include "blitz/object/elf.hpp"
#include "object/byteWriter.hpp"

#include <format>
#include <limits>
#include <utility>

namespace blitz::object
{
namespace elf
{

Machine machineOf(Arch arch)
{
    switch (arch)
    {
    case Arch::X86_64:
        return Machine::X86_64;
    case Arch::AArch64:
        return Machine::AArch64;
    default:
        return Machine::RiscV;
    }
}

std::uint32_t relocationType(RelocationKind kind)
{
    switch (kind)
    {
    case RelocationKind::Absolute64:
        return 1;
    case RelocationKind::Relative32:
        return 2;
    case RelocationKind::X86Call32:
        return 4;
    case RelocationKind::X86TableLoad32:
        return 42;
    case RelocationKind::X86ThreadOffset32:
        return 23;
    }
    std::unreachable();
}

} // namespace elf

namespace
{

using namespace elf;

std::uint64_t sectionFlags(SectionKind kind)
{
    switch (kind)
    {
    case SectionKind::Code:
        return Loaded | Executable;
    case SectionKind::ReadOnly:
        return Loaded;
    case SectionKind::RelocatedReadOnly:
    case SectionKind::Data:
        return Loaded | Writable;
    case SectionKind::ThreadData:
        return Loaded | Writable | PerThread;
    }
    std::unreachable();
}

SymbolEntry symbolEntry(const SymbolData& symbol)
{
    SymbolEntry entry;
    const SymbolBinding binding = symbol.binding == Binding::Local    ? SymbolBinding::Local
                                  : symbol.binding == Binding::Global ? SymbolBinding::Global
                                                                      : SymbolBinding::Weak;
    const bool isThreadLocal = symbol.kind == SymbolKind::ThreadLocal;
    entry.setInfo(binding, isThreadLocal                         ? SymbolType::ThreadLocal
                           : !symbol.isDefined()                 ? SymbolType::None
                           : symbol.kind == SymbolKind::Function ? SymbolType::Function
                           : symbol.kind == SymbolKind::Data     ? SymbolType::Data
                                                                 : SymbolType::None);
    entry.other = std::to_underlying(
        symbol.visibility == SymbolVisibility::Hidden      ? Visibility::Hidden
        : symbol.visibility == SymbolVisibility::Protected ? Visibility::Protected
                                                           : Visibility::Default);
    entry.value = symbol.offset;
    entry.size = symbol.size;
    return entry;
}

} // namespace

Result<std::vector<std::uint8_t>> writeElf(const Object& object)
{
    // Section numbers: none, then for each group its list, then the sections of the object,
    // their relocations, and the tables.
    if (object.sections.size() > std::numeric_limits<std::uint32_t>::max() / 4)
    {
        return failure("the object has too many sections for one file");
    }
    std::vector<bool> isUsed(object.symbols.size());
    std::size_t groupCount = 0;
    for (const SectionData& section : object.sections)
    {
        groupCount += section.group.isValid() ? 1U : 0U;
        for (const Relocation& relocation : section.relocations)
        {
            isUsed[relocation.symbol.index()] = true;
        }
    }
    const auto sectionNumber = [&](std::size_t index)
    { return static_cast<std::uint32_t>(1 + groupCount + index); };

    // Local symbols come first. Declared symbols that nothing uses are left out.
    ByteWriter symbols;
    NameTable symbolNames;
    symbols.writeEntry(SymbolEntry());
    ByteWriter extendedSections; // For section numbers that the symbols have no space for.
    extendedSections.write(std::uint32_t{0});
    bool needsExtended = false;
    std::vector<std::uint32_t> symbolNumbers(object.symbols.size());
    std::uint32_t symbolCount = 1;
    std::uint32_t localCount = 1;
    for (const bool wantsLocal : {true, false})
    {
        for (std::size_t index = 0; index < object.symbols.size(); ++index)
        {
            const SymbolData& symbol = object.symbols[index];
            if ((symbol.binding == Binding::Local) != wantsLocal ||
                (!symbol.isDefined() && !isUsed[index]))
            {
                continue;
            }
            symbolNumbers[index] = symbolCount++;
            const std::uint32_t section =
                symbol.isDefined() ? sectionNumber(symbol.section.index()) : 0;
            const bool isExtended = section >= FirstReservedSection;
            needsExtended |= isExtended;
            SymbolEntry entry = symbolEntry(symbol);
            entry.name = symbolNames.add(symbol.name);
            entry.section = isExtended ? ExtendedSection : static_cast<std::uint16_t>(section);
            symbols.writeEntry(entry);
            extendedSections.write(isExtended ? section : std::uint32_t{0});
        }
        if (wantsLocal)
        {
            localCount = symbolCount;
        }
    }

    ByteWriter file;
    file.writeEntry(FileHeader());
    NameTable sectionNames;
    std::vector<SectionHeader> headers(1);
    const auto addSection =
        [&](SectionHeader header, std::string_view name, std::span<const std::uint8_t> content)
    {
        file.align(header.alignment);
        header.name = sectionNames.add(name);
        header.offset = file.size();
        if (header.type != SectionType::Zero)
        {
            header.size = content.size();
            file.write(content);
        }
        headers.push_back(header);
    };

    std::size_t relocationSections = 0;
    std::vector<std::uint32_t> relocationNumbers(object.sections.size());
    for (std::size_t index = 0; index < object.sections.size(); ++index)
    {
        if (!object.sections[index].relocations.empty())
        {
            relocationNumbers[index] = sectionNumber(object.sections.size() + relocationSections++);
        }
    }
    const std::uint32_t symbolTable = sectionNumber(object.sections.size() + relocationSections);
    for (std::size_t index = 0; index < object.sections.size(); ++index)
    {
        const SectionData& section = object.sections[index];
        if (!section.group.isValid())
        {
            continue;
        }
        ByteWriter members;
        members.write(std::uint32_t{1}); // Keep one group of those with the same symbol.
        members.write(sectionNumber(index));
        if (relocationNumbers[index] != 0)
        {
            members.write(relocationNumbers[index]);
        }
        addSection({.type = SectionType::Group,
                    .link = symbolTable,
                    .info = symbolNumbers[section.group.index()],
                    .alignment = 4,
                    .entrySize = std::uint64_t{4}},
                   ".group", members.bytes);
    }
    for (const SectionData& section : object.sections)
    {
        const std::uint64_t flags =
            sectionFlags(section.kind) | (section.group.isValid() ? InGroup : 0);
        if (section.bytes.empty() && section.zeroTail != 0)
        {
            addSection({.type = SectionType::Zero,
                        .flags = flags,
                        .size = section.zeroTail,
                        .alignment = section.alignment},
                       section.name, {});
            continue;
        }
        addSection({.type = SectionType::Content, .flags = flags, .alignment = section.alignment},
                   section.name, section.bytes);
        file.writeZeros(section.zeroTail);
        headers.back().size = section.size();
    }
    for (std::size_t index = 0; index < object.sections.size(); ++index)
    {
        const SectionData& section = object.sections[index];
        if (section.relocations.empty())
        {
            continue;
        }
        ByteWriter relocations;
        for (const Relocation& relocation : section.relocations)
        {
            relocations.writeEntry(
                RelocationEntry{.offset = relocation.offset,
                                .type = relocationType(relocation.kind),
                                .symbol = symbolNumbers[relocation.symbol.index()],
                                .addend = relocation.addend});
        }
        addSection({.type = SectionType::Relocations,
                    .flags = InfoIsSection | (section.group.isValid() ? InGroup : 0),
                    .link = symbolTable,
                    .info = sectionNumber(index),
                    .alignment = 8,
                    .entrySize = sizeof(RelocationEntry)},
                   std::format(".rela{}", section.name), relocations.bytes);
    }
    addSection({.type = SectionType::Symbols,
                .link = symbolTable + 1,
                .info = localCount,
                .alignment = 8,
                .entrySize = sizeof(SymbolEntry)},
               ".symtab", symbols.bytes);
    addSection({.type = SectionType::Names}, ".strtab", symbolNames.bytes);
    if (needsExtended)
    {
        addSection({.type = SectionType::ExtendedSections,
                    .link = symbolTable,
                    .alignment = 4,
                    .entrySize = 4},
                   ".symtab_shndx", extendedSections.bytes);
    }
    // Tells that the program needs no executable stack.
    addSection({.type = SectionType::Content}, ".note.GNU-stack", {});
    const std::uint32_t namesName = sectionNames.add(".shstrtab");
    addSection({.type = SectionType::Names}, "", sectionNames.bytes);
    headers.back().name = namesName;

    file.align(8);
    const std::uint64_t headerOffset = file.size();
    const auto count = static_cast<std::uint32_t>(headers.size());
    FileHeader start{.machine = machineOf(object.target.arch), .sectionOffset = headerOffset};
    if (count < FirstReservedSection)
    {
        start.sectionCount = static_cast<std::uint16_t>(count);
        start.nameSection = static_cast<std::uint16_t>(count - 1);
    }
    else
    {
        headers[0].size = count;
        headers[0].link = count - 1;
        start.nameSection = ExtendedSection;
    }
    for (const SectionHeader& header : headers)
    {
        file.writeEntry(header);
    }
    ByteWriter beginning;
    beginning.writeEntry(start);
    std::ranges::copy(beginning.bytes, file.bytes.begin());
    return std::move(file.bytes);
}

} // namespace blitz::object
