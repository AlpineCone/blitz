#include "link/inputFile.hpp"

#include "link/outputSection.hpp"

#include <algorithm>
#include <cstring>
#include <format>

namespace blitz::link
{

using elf::RelocationEntry;
using elf::SectionHeader;
using elf::SectionType;
using elf::SymbolEntry;

std::uint64_t MergedPiece::address() const
{
    return parent->address + offset;
}

std::pair<MergedPiece*, std::uint64_t> SectionPieces::find(std::uint64_t offset) const
{
    const auto after = std::ranges::upper_bound(offsets, offset);
    if (after == offsets.begin())
    {
        return {nullptr, 0};
    }
    const auto position = static_cast<std::size_t>(after - offsets.begin()) - 1;
    return {pieces[position], offset - offsets[position]};
}

std::uint64_t InputSection::address() const
{
    return output != nullptr ? output->address + offset : 0;
}

std::string_view InputFile::entryName(const SymbolEntry& entry) const
{
    if (entry.name >= names.size())
    {
        return {};
    }
    const char* const start = names.data() + entry.name;
    return {start, ::strnlen(start, names.size() - entry.name)};
}

std::optional<std::span<const std::uint8_t>> InputFile::range(std::uint64_t offset,
                                                              std::uint64_t size) const
{
    if (offset > content.size() || size > content.size() - offset)
    {
        return std::nullopt;
    }
    return content.subspan(offset, size);
}

bool InputFile::damaged(Problems& problems, std::string_view what) const
{
    problems.add(number, 0, std::format("{} is damaged: {}", name, what));
    return false;
}

bool InputFile::readHeaders(Problems& problems, elf::Machine machine)
{
    if (content.size() < sizeof(elf::FileHeader))
    {
        return damaged(problems, "it is too short");
    }
    const auto& header = *reinterpret_cast<const elf::FileHeader*>(content.data());
    if (header.machine != machine)
    {
        problems.add(number, 0, std::format("{} is for another machine", name));
        return false;
    }
    if (header.sectionOffset == 0)
    {
        return true;
    }
    const auto first = range(header.sectionOffset, sizeof(SectionHeader));
    if (!first || header.sectionHeaderSize != sizeof(SectionHeader))
    {
        return damaged(problems, "its section table is outside of the file");
    }
    const auto* const start = reinterpret_cast<const SectionHeader*>(first->data());
    const std::uint64_t count =
        header.sectionCount != 0 ? std::uint64_t{header.sectionCount} : std::uint64_t{start->size};
    if (count > content.size() / sizeof(SectionHeader) ||
        !range(header.sectionOffset, count * sizeof(SectionHeader)))
    {
        return damaged(problems, "its section table is outside of the file");
    }
    headers = {start, count};
    return true;
}

namespace
{

std::string_view asText(std::span<const std::uint8_t> bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace

std::string_view ObjectFile::globalName(std::size_t index)
{
    const std::string_view full = entryName(entries[index]);
    const std::size_t mark = full.find('@');
    if (mark == std::string_view::npos)
    {
        return full;
    }
    const bool isDefault = full.substr(mark).starts_with("@@");
    if (entries[index].section != elf::UndefinedSection)
    {
        namedVersions.emplace_back(index, full.substr(mark + (isDefault ? 2 : 1)));
    }
    return isDefault ? full.substr(0, mark) : full;
}

bool ObjectFile::readSymbols(Problems& problems, SymbolTable& table, elf::Machine machine)
{
    if (!readHeaders(problems, machine))
    {
        return false;
    }
    for (const SectionHeader& header : headers)
    {
        if (header.type == SectionType::ExtendedSections)
        {
            const auto larger = arrayIn<Little32>(header);
            if (!larger)
            {
                return damaged(problems, "its section numbers are outside of the file");
            }
            extendedSections = *larger;
        }
        if (header.type != SectionType::Symbols)
        {
            continue;
        }
        const auto symbolEntries = arrayIn<SymbolEntry>(header);
        const auto text = header.link < headers.size()
                              ? range(headers[header.link].offset, headers[header.link].size)
                              : std::nullopt;
        if (!symbolEntries || !text || header.info > symbolEntries->size())
        {
            return damaged(problems, "its symbols are outside of the file");
        }
        entries = *symbolEntries;
        names = asText(*text);
        firstGlobal = header.info;
    }
    symbols.resize(entries.size());
    for (std::size_t index = firstGlobal; index < entries.size(); ++index)
    {
        if (!isLazy || entries[index].section != elf::UndefinedSection)
        {
            symbols[index] = table.intern(globalName(index));
        }
    }
    return true;
}

void ObjectFile::readReferences(SymbolTable& table)
{
    for (std::size_t index = firstGlobal; index < entries.size(); ++index)
    {
        if (symbols[index] == nullptr)
        {
            symbols[index] = table.intern(globalName(index));
        }
    }
}

std::uint32_t ObjectFile::sectionNumber(std::size_t symbol) const
{
    const std::uint16_t position = entries[symbol].section;
    if (position == elf::ExtendedSection && symbol < extendedSections.size())
    {
        return extendedSections[symbol];
    }
    return position >= elf::FirstReservedSection ? 0 : position;
}

InputSection* ObjectFile::sectionOf(std::size_t symbol)
{
    const std::uint32_t position = sectionNumber(symbol);
    return position != 0 && position < sections.size() ? &sections[position] : nullptr;
}

bool ObjectFile::readSections(Problems& problems, SymbolTable& table)
{
    if (headers.empty())
    {
        return true;
    }
    const auto& header = *reinterpret_cast<const elf::FileHeader*>(content.data());
    const std::uint32_t nameSection = header.nameSection == elf::ExtendedSection
                                          ? std::uint32_t{headers[0].link}
                                          : std::uint32_t{header.nameSection};
    if (nameSection >= headers.size())
    {
        return damaged(problems, "its section names are missing");
    }
    const auto text = range(headers[nameSection].offset, headers[nameSection].size);
    if (!text)
    {
        return damaged(problems, "its section names are outside of the file");
    }
    const std::string_view sectionNames = asText(*text);
    constexpr std::uint64_t largestAlignment = std::uint64_t{1} << 30;
    for (std::size_t index = 0; index < headers.size(); ++index)
    {
        const SectionHeader& item = headers[index];
        InputSection& section = sections.emplace_back();
        section.file = this;
        section.index = static_cast<std::uint32_t>(index);
        section.type = item.type;
        section.flags = item.flags;
        section.entrySize = item.entrySize;
        section.linked = item.link;
        section.size = item.size;
        section.alignment = std::max<std::uint64_t>(item.alignment, 1);
        if (item.name < sectionNames.size())
        {
            const char* const start = sectionNames.data() + item.name;
            section.name = {start, ::strnlen(start, sectionNames.size() - item.name)};
        }
        if (!std::has_single_bit(section.alignment) || section.alignment > largestAlignment)
        {
            return damaged(problems,
                           std::format("the alignment of `{}` is not valid", section.name));
        }
        if (item.type != SectionType::Zero && item.type != SectionType::None)
        {
            const auto bytes = range(item.offset, item.size);
            if (!bytes)
            {
                return damaged(
                    problems, std::format("the section `{}` is outside of the file", section.name));
            }
            section.content = *bytes;
        }
        switch (item.type)
        {
        case SectionType::None:
        case SectionType::Symbols:
        case SectionType::Names:
        case SectionType::ExtendedSections:
        case SectionType::Relocations:
        case SectionType::AddressSignificance:
            break;
        case SectionType::ShortRelocations:
            return damaged(problems, "it has a kind of relocations that this machine does not use");
        case SectionType::Group:
        {
            const auto members = arrayIn<Little32>(item);
            if (!members || members->empty() || item.info >= entries.size())
            {
                return damaged(problems, "it has a section group without a name");
            }
            if (members->front() == 1)
            {
                // Some compilers name a group after a section, which only matters inside the file.
                Symbol* const owner = item.info >= firstGlobal
                                          ? symbols[item.info]
                                          : table.intern(entryName(entries[item.info]));
                if (!owner->name.empty())
                {
                    groups.push_back({.owner = owner, .members = members->subspan(1)});
                }
            }
            break;
        }
        default:
            // These notes only make sense if all files have them.
            section.isAlive = (item.flags & elf::Excluded) == 0 &&
                              section.name != ".note.gnu.property" &&
                              section.name != ".note.GNU-stack" && section.name != ".gnu.warning" &&
                              !section.name.starts_with(".gnu.lto_");
            if (section.name == ".note.GNU-stack")
            {
                needsExecutableStack = (item.flags & elf::Executable) != 0;
            }
            if (item.size != 0 &&
                (section.name == ".ctors" || section.name == ".dtors" ||
                 section.name.starts_with(".ctors.") || section.name.starts_with(".dtors.")))
            {
                problems.add(number, index,
                             std::format("{} has constructors in `{}`, an old form that is not "
                                         "supported. Newer compilers use `.init_array`",
                                         name, section.name));
                return false;
            }
            if ((item.flags & elf::Compressed) != 0)
            {
                problems.add(number, index,
                             std::format("{} has compressed debug information, which is not "
                                         "supported yet",
                                         name));
                return false;
            }
            break;
        }
    }
    for (const SectionHeader& item : headers)
    {
        if (item.type != SectionType::Relocations || item.info == 0)
        {
            continue;
        }
        const auto relocations = arrayIn<RelocationEntry>(item);
        if (!relocations || item.info >= sections.size())
        {
            return damaged(problems, "its relocations are outside of the file");
        }
        sections[item.info].relocations = *relocations;
    }
    for (std::size_t index = 0; index < firstGlobal; ++index)
    {
        const SymbolEntry& entry = entries[index];
        Symbol& symbol = locals.emplace_back();
        symbols[index] = &symbol;
        symbol.file = this;
        symbol.index = static_cast<std::uint32_t>(index);
        symbol.type = entry.type();
        symbol.visibility = elf::Visibility::Hidden;
        symbol.value = entry.value;
        symbol.section = sectionOf(index);
        symbol.name = symbol.type == elf::SymbolType::Section && symbol.section != nullptr
                          ? symbol.section->name
                          : entryName(entry);
    }
    return true;
}

InputSection& ObjectFile::addCommon(std::uint64_t size, std::uint64_t alignment, bool isThreadLocal)
{
    InputSection& section = sections.emplace_back();
    section.file = this;
    section.index = static_cast<std::uint32_t>(sections.size() - 1);
    section.name = isThreadLocal ? ".tbss" : ".bss";
    section.type = SectionType::Zero;
    section.flags = elf::Loaded | elf::Writable | (isThreadLocal ? elf::PerThread : 0);
    section.size = size;
    section.alignment = std::max<std::uint64_t>(alignment, 1);
    section.isAlive = true;
    return section;
}

bool ObjectFile::readUnwind(Problems& problems)
{
    for (InputSection& section : sections)
    {
        if (section.isAlive && section.name == ".eh_frame" && section.isLoaded())
        {
            // The entries take part on their own.
            section.isAlive = false;
            section.isUnwindData = true;
            if (!splitUnwind(problems, section))
            {
                return false;
            }
        }
    }
    std::ranges::stable_sort(unwindEntries, {},
                             [](const UnwindEntry& entry) { return entry.function->index; });
    for (std::size_t index = 0; index < unwindEntries.size(); ++index)
    {
        InputSection& function = *unwindEntries[index].function;
        if (function.unwindCount++ == 0)
        {
            function.firstUnwind = static_cast<std::uint32_t>(index);
        }
    }
    return true;
}

bool ObjectFile::splitUnwind(Problems& problems, InputSection& section)
{
    std::vector<std::pair<std::uint64_t, std::uint32_t>> commons; // Position in the input.
    std::span<const RelocationEntry> left = section.relocations;
    if (!std::ranges::is_sorted(left, {}, &RelocationEntry::offset))
    {
        return damaged(problems, "the relocations of its unwind data are not in order");
    }
    std::uint64_t offset = 0;
    while (offset + 4 <= section.content.size())
    {
        const std::uint32_t length =
            *reinterpret_cast<const Little32*>(section.content.data() + offset);
        if (length == 0)
        {
            break;
        }
        const std::uint64_t size = std::uint64_t{length} + 4;
        if (length == 0xffffffff || length < 4 || size > section.content.size() - offset)
        {
            return damaged(problems, "its unwind data has an entry with a wrong length");
        }
        UnwindEntry entry{.content = section.content.subspan(offset, size),
                          .relocations = {},
                          .inputOffset = offset,
                          .section = &section};
        while (!left.empty() && left.front().offset < offset)
        {
            left = left.subspan(1);
        }
        std::size_t count = 0;
        while (count < left.size() && left[count].offset < offset + size)
        {
            ++count;
        }
        entry.relocations = left.first(count);
        left = left.subspan(count);
        const std::uint32_t identity = *reinterpret_cast<const Little32*>(entry.content.data() + 4);
        if (identity == 0)
        {
            commons.emplace_back(offset, static_cast<std::uint32_t>(unwindCommons.size()));
            unwindCommons.push_back(entry);
        }
        else
        {
            const auto common = std::ranges::find(commons, offset + 4 - identity,
                                                  &std::pair<std::uint64_t, std::uint32_t>::first);
            if (common == commons.end())
            {
                return damaged(problems, "its unwind data refers to a missing entry");
            }
            entry.common = common->second;
            // Without a relocation, it belongs to code that was left out before.
            if (!entry.relocations.empty() && entry.relocations.front().symbol < entries.size())
            {
                entry.function = sectionOf(entry.relocations.front().symbol);
            }
            if (entry.function != nullptr)
            {
                unwindEntries.push_back(entry);
            }
        }
        offset += size;
    }
    return true;
}

bool SharedFile::read(Problems& problems, SymbolTable& table, elf::Machine machine)
{
    if (!readHeaders(problems, machine))
    {
        return false;
    }
    const auto& header = *reinterpret_cast<const elf::FileHeader*>(content.data());
    if (const auto bytes =
            range(header.segmentOffset, header.segmentCount * sizeof(elf::SegmentHeader)))
    {
        segments = {reinterpret_cast<const elf::SegmentHeader*>(bytes->data()),
                    header.segmentCount};
    }
    const SectionHeader* definitions = nullptr;
    const SectionHeader* dynamic = nullptr;
    for (const SectionHeader& section : headers)
    {
        if (section.type == SectionType::DynamicSymbols)
        {
            const auto symbolEntries = arrayIn<SymbolEntry>(section);
            const auto text = section.link < headers.size()
                                  ? range(headers[section.link].offset, headers[section.link].size)
                                  : std::nullopt;
            if (!symbolEntries || !text || section.info > symbolEntries->size())
            {
                return damaged(problems, "its symbols are outside of the file");
            }
            entries = *symbolEntries;
            names = asText(*text);
            firstGlobal = section.info;
        }
        else if (section.type == SectionType::VersionNumbers)
        {
            const auto numbers = arrayIn<Little16>(section);
            if (!numbers)
            {
                return damaged(problems, "its versions are outside of the file");
            }
            versions = *numbers;
        }
        else if (section.type == SectionType::VersionDefinitions)
        {
            definitions = &section;
        }
        else if (section.type == SectionType::Dynamic)
        {
            dynamic = &section;
        }
    }
    if (!versions.empty() && versions.size() != entries.size())
    {
        return damaged(problems, "it does not have a version for each symbol");
    }
    const auto textAt = [&](std::uint64_t offset) -> std::string_view
    {
        return offset < names.size()
                   ? std::string_view(names.data() + offset,
                                      ::strnlen(names.data() + offset, names.size() - offset))
                   : std::string_view();
    };
    if (dynamic != nullptr)
    {
        const auto items = arrayIn<elf::DynamicEntry>(*dynamic);
        for (const elf::DynamicEntry& item : items.value_or(std::span<const elf::DynamicEntry>()))
        {
            if (item.tag == elf::DynamicTag::End)
            {
                break;
            }
            if (item.tag == elf::DynamicTag::LibraryName)
            {
                libraryName = textAt(item.value);
            }
        }
    }
    if (definitions != nullptr)
    {
        const auto bytes = range(definitions->offset, definitions->size);
        std::uint64_t offset = 0;
        for (std::uint32_t left = definitions->info; left != 0 && bytes; --left)
        {
            if (offset + sizeof(elf::VersionDefinition) > bytes->size())
            {
                return damaged(problems, "its versions are outside of the file");
            }
            const auto& item =
                *reinterpret_cast<const elf::VersionDefinition*>(bytes->data() + offset);
            const std::uint64_t place = offset + item.names;
            if (place + sizeof(elf::VersionName) > bytes->size())
            {
                return damaged(problems, "its versions are outside of the file");
            }
            const std::size_t versionNumber = item.number & 0x7fff;
            versionNames.resize(std::max(versionNames.size(), versionNumber + 1));
            versionNames[versionNumber] =
                textAt(reinterpret_cast<const elf::VersionName*>(bytes->data() + place)->name);
            if (item.next == 0)
            {
                break;
            }
            offset += item.next;
        }
    }
    symbols.resize(entries.size());
    for (std::size_t index = firstGlobal; index < entries.size(); ++index)
    {
        const SymbolEntry& entry = entries[index];
        const std::uint16_t version =
            versions.empty() ? elf::GlobalVersion : std::uint16_t{versions[index]};
        if (entry.section != elf::UndefinedSection &&
            (version == elf::LocalVersion ||
             ((version & elf::HiddenVersion) != 0 && versionOf(index) >= versionNames.size())))
        {
            continue;
        }
        const std::string_view plain = entryName(entry);
        if (entry.section != elf::UndefinedSection && (version & elf::HiddenVersion) != 0)
        {
            // Only found by a reference that names the version.
            const std::string& full = versionedNames.emplace_back(
                std::format("{}@{}", plain, versionNames[versionOf(index)]));
            symbols[index] = table.intern(full);
            continue;
        }
        symbols[index] = table.intern(plain);
    }
    return true;
}

std::uint16_t SharedFile::versionOf(std::size_t symbol) const
{
    return versions.empty() ? elf::GlobalVersion
                            : static_cast<std::uint16_t>(versions[symbol] & ~elf::HiddenVersion);
}

std::uint64_t SharedFile::alignmentOf(const SymbolEntry& entry) const
{
    const std::uint64_t ofSection =
        entry.section < headers.size()
            ? std::max<std::uint64_t>(
                  std::bit_floor(std::uint64_t{headers[entry.section].alignment}), 1)
            : 1;
    return entry.value == 0
               ? ofSection
               : std::min(ofSection,
                          std::uint64_t{1} << std::countr_zero(std::uint64_t{entry.value}));
}

bool SharedFile::isReadOnly(const SymbolEntry& entry) const
{
    for (const elf::SegmentHeader& segment : segments)
    {
        const bool isInside =
            entry.value >= segment.address && entry.value < segment.address + segment.memorySize;
        if (isInside && segment.type == elf::SegmentType::ReadOnlyAfterStart)
        {
            return true;
        }
        if (isInside && segment.type == elf::SegmentType::Load &&
            (segment.flags & elf::MayWrite) == 0)
        {
            return true;
        }
    }
    return false;
}

} // namespace blitz::link
