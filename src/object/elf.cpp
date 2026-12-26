#include "object/elf.hpp"

#include "blitz/object/elf.hpp"

#include <format>
#include <limits>

namespace blitz::object
{
namespace elf
{

void write(ByteWriter& out, const FileHeader& header, Arch arch)
{
    constexpr std::uint8_t identification[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    out.write(identification);
    out.write(static_cast<std::uint16_t>(header.type));
    const std::uint16_t machine = arch == Arch::X86_64 ? 62 : arch == Arch::AArch64 ? 183 : 243;
    out.write(machine);
    out.write(std::uint32_t{1});
    out.write(header.entry);
    out.write(header.segmentOffset);
    out.write(header.sectionOffset);
    out.write(std::uint32_t{0}); // Flags
    out.write(static_cast<std::uint16_t>(FileHeaderSize));
    out.write(static_cast<std::uint16_t>(SegmentHeaderSize));
    out.write(header.segmentCount);
    out.write(static_cast<std::uint16_t>(SectionHeaderSize));
    out.write(header.sectionCount);
    out.write(header.nameSection);
}

void write(ByteWriter& out, const SectionHeader& header)
{
    out.write(header.name);
    out.write(static_cast<std::uint32_t>(header.type));
    out.write(header.flags);
    out.write(header.address);
    out.write(header.offset);
    out.write(header.size);
    out.write(header.link);
    out.write(header.info);
    out.write(header.alignment);
    out.write(header.entrySize);
}

void write(ByteWriter& out, const SegmentHeader& header)
{
    out.write(static_cast<std::uint32_t>(header.type));
    out.write(header.flags);
    out.write(header.offset);
    out.write(header.address);
    out.write(header.address);
    out.write(header.fileSize);
    out.write(header.memorySize);
    out.write(header.alignment);
}

void write(ByteWriter& out, const SymbolData& symbol, std::uint32_t name, std::uint16_t section,
           std::uint64_t value)
{
    const unsigned binding = symbol.binding == Binding::Local    ? 0
                             : symbol.binding == Binding::Global ? 1
                                                                 : 2;
    const unsigned kind = !symbol.isDefined() && symbol.kind != SymbolKind::ThreadLocal ? 0
                          : symbol.kind == SymbolKind::Function                         ? 2
                          : symbol.kind == SymbolKind::Data                             ? 1
                          : symbol.kind == SymbolKind::ThreadLocal                      ? 6
                                                                                        : 0;
    const unsigned visibility = symbol.visibility == SymbolVisibility::Hidden      ? 2
                                : symbol.visibility == SymbolVisibility::Protected ? 3
                                                                                   : 0;
    out.write(name);
    out.write(static_cast<std::uint8_t>(binding << 4 | kind));
    out.write(static_cast<std::uint8_t>(visibility));
    out.write(section);
    out.write(value);
    out.write(symbol.size);
}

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
        return Loaded | Writable | ThreadLocal;
    }
    return 0;
}

} // namespace elf

namespace
{

using namespace elf;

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
    return 0;
}

} // namespace

Result<std::vector<std::uint8_t>> writeElf(const Object& object)
{
    // Section numbers: none, then for each group its list, then the sections of the object,
    // their relocations, and the tables.
    constexpr std::size_t mostSections = 0xff00;
    if (object.sections.size() * 3 + 8 > mostSections)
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
    symbols.writeZeros(SymbolSize);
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
            write(symbols, symbol, symbolNames.add(symbol.name),
                  static_cast<std::uint16_t>(section), symbol.offset);
        }
        if (wantsLocal)
        {
            localCount = symbolCount;
        }
    }

    ByteWriter file;
    file.writeZeros(FileHeaderSize);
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
                    .entrySize = 4},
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
        headers.back().size += section.zeroTail;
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
            relocations.write(relocation.offset);
            relocations.write(std::uint64_t{symbolNumbers[relocation.symbol.index()]} << 32 |
                              relocationType(relocation.kind));
            relocations.write(static_cast<std::uint64_t>(relocation.addend));
        }
        addSection({.type = SectionType::Relocations,
                    .flags = InfoIsSection | (section.group.isValid() ? InGroup : 0),
                    .link = symbolTable,
                    .info = sectionNumber(index),
                    .alignment = 8,
                    .entrySize = RelocationSize},
                   std::format(".rela{}", section.name), relocations.bytes);
    }
    addSection({.type = SectionType::Symbols,
                .link = symbolTable + 1,
                .info = localCount,
                .alignment = 8,
                .entrySize = SymbolSize},
               ".symtab", symbols.bytes);
    addSection({.type = SectionType::Names}, ".strtab", symbolNames.bytes);
    // Tells that the program needs no executable stack.
    addSection({.type = SectionType::Content}, ".note.GNU-stack", {});
    const std::uint32_t namesName = sectionNames.add(".shstrtab");
    addSection({.type = SectionType::Names}, "", sectionNames.bytes);
    headers.back().name = namesName;

    file.align(8);
    const std::uint64_t headerOffset = file.size();
    for (const SectionHeader& header : headers)
    {
        write(file, header);
    }
    ByteWriter start;
    write(start,
          FileHeader{.type = FileType::Relocatable,
                     .sectionOffset = headerOffset,
                     .sectionCount = static_cast<std::uint16_t>(headers.size()),
                     .nameSection = static_cast<std::uint16_t>(headers.size() - 1)},
          object.target.arch);
    std::ranges::copy(start.bytes, file.bytes.begin());
    return std::move(file.bytes);
}

} // namespace blitz::object
