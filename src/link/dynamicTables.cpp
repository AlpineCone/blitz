#include "link/state.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

// What the loader reads: symbols, their versions, and where everything is.
namespace blitz::link
{

using elf::SectionType;

namespace
{

// The name without a version.
[[nodiscard]] std::string_view plainName(const Symbol& symbol)
{
    return symbol.name.substr(0, symbol.name.find('@'));
}

[[nodiscard]] bool isFixedJump(const Symbol& symbol)
{
    return (symbol.needs.load(std::memory_order_relaxed) & need::FixedJump) != 0;
}

// Whether others can find the symbol in this file.
[[nodiscard]] bool isFound(const Symbol& symbol)
{
    return symbol.isExported || symbol.isCopied() || isFixedJump(symbol);
}

// The hash that the version tables use.
[[nodiscard]] std::uint32_t oldHash(std::string_view name)
{
    std::uint32_t hash = 0;
    for (const char character : name)
    {
        hash = (hash << 4) + static_cast<std::uint8_t>(character);
        const std::uint32_t high = hash & 0xf0000000;
        hash = (hash ^ high >> 24) & ~high;
    }
    return hash;
}

} // namespace

DynamicNames::DynamicNames() : Chunk(".dynstr", SectionType::Names, elf::Loaded) {}

std::uint32_t DynamicNames::add(std::string_view text)
{
    const auto [place, isNew] = known.try_emplace(std::string(text), 0);
    if (isNew)
    {
        place->second = table.add(text);
    }
    return place->second;
}

void DynamicNames::measure(Link& /*link*/)
{
    size = table.bytes.size();
}

void DynamicNames::write(Link& /*link*/, std::span<std::uint8_t> output)
{
    std::ranges::copy(table.bytes, output.begin());
}

DynamicSymbols::DynamicSymbols() : Chunk(".dynsym", SectionType::DynamicSymbols, elf::Loaded, 8)
{
    entrySize = sizeof(elf::SymbolEntry);
}

void DynamicSymbols::finish(Link& link)
{
    std::ranges::copy_if(link.listedSymbols, std::back_inserter(symbols),
                         [](const Symbol* symbol) { return symbol->isDynamic; });
    const auto found = std::ranges::stable_partition(symbols, [](const Symbol* symbol)
    { return !isFound(*symbol); });
    firstFound = static_cast<std::size_t>(found.begin() - symbols.begin());
    if (!found.empty())
    {
        const std::uint32_t buckets = SymbolHashes::bucketCount(found.size());
        std::ranges::stable_sort(found, {}, [&](const Symbol* symbol)
        { return SymbolHashes::hash(plainName(*symbol)) % buckets; });
    }
    for (std::size_t index = 0; index < symbols.size(); ++index)
    {
        link.symbolEntries[symbols[index]->entries].dynamic = static_cast<std::uint32_t>(index + 1);
        nameOffsets.push_back(link.dynamicNames->add(plainName(*symbols[index])));
    }
    size = (symbols.size() + 1) * entrySize;
    linkedTo = link.dynamicNames;
    info = 1;
}

void DynamicSymbols::write(Link& link, std::span<std::uint8_t> output)
{
    for (std::size_t index = 0; index < symbols.size(); ++index)
    {
        const Symbol& symbol = *symbols[index];
        elf::SymbolEntry entry{.name = nameOffsets[index]};
        auto binding = symbol.isWeak ? elf::SymbolBinding::Weak : elf::SymbolBinding::Global;
        if (symbol.file != nullptr)
        {
            const elf::SymbolEntry& original = symbol.file->entries[symbol.index];
            entry.size = original.size;
            if (original.binding() == elf::SymbolBinding::Unique && !symbol.file->isShared)
            {
                binding = elf::SymbolBinding::Unique;
            }
        }
        if (symbol.isExported || symbol.isCopied())
        {
            entry.section = link.sectionNumberOf(symbol);
            entry.value = symbol.type == elf::SymbolType::ThreadLocal
                              ? symbol.address() - link.threadSegment.address
                              : symbol.address();
            entry.other = std::to_underlying(symbol.visibility);
        }
        else
        {
            binding = symbol.isRequired.load(std::memory_order_relaxed) ? elf::SymbolBinding::Global
                                                                        : elf::SymbolBinding::Weak;
            entry.size = std::uint64_t{0};
            entry.value = isFixedJump(symbol) ? link.callAddress(symbol) : 0;
        }
        entry.setInfo(binding, symbol.type);
        std::memcpy(output.data() + (index + 1) * entrySize, &entry, sizeof(entry));
    }
}

SymbolHashes::SymbolHashes() : Chunk(".gnu.hash", SectionType::GnuHash, elf::Loaded, 8) {}

std::uint32_t SymbolHashes::hash(std::string_view name)
{
    std::uint32_t result = 5381;
    for (const char character : name)
    {
        result = result * 33 + static_cast<std::uint8_t>(character);
    }
    return result;
}

std::uint32_t SymbolHashes::bucketCount(std::size_t symbolCount)
{
    return static_cast<std::uint32_t>(symbolCount / 8 + 1);
}

namespace
{

constexpr std::uint32_t FilterShift = 26;

// A filter that answers most searches for names that the file does not have.
[[nodiscard]] std::uint32_t filterSize(std::size_t symbolCount)
{
    return static_cast<std::uint32_t>(std::bit_ceil(symbolCount * 12 / 64 + 1));
}

} // namespace

void SymbolHashes::measure(Link& link)
{
    const std::size_t count = link.dynamicSymbols->symbols.size() - link.dynamicSymbols->firstFound;
    size = 16 + std::uint64_t{filterSize(count)} * 8 + bucketCount(count) * std::uint64_t{4} +
           count * 4;
    linkedTo = link.dynamicSymbols;
}

void SymbolHashes::write(Link& link, std::span<std::uint8_t> output)
{
    const DynamicSymbols& table = *link.dynamicSymbols;
    const std::span found = std::span(table.symbols).subspan(table.firstFound);
    const std::uint32_t buckets = bucketCount(found.size());
    const std::uint32_t filters = filterSize(found.size());
    const auto numbers = [&](std::uint64_t offset)
    { return reinterpret_cast<Little32*>(output.data() + offset); };
    Little32* const header = numbers(0);
    header[0] = buckets;
    header[1] = static_cast<std::uint32_t>(table.firstFound + 1);
    header[2] = filters;
    header[3] = FilterShift;
    auto* const filter = reinterpret_cast<Little64*>(output.data() + 16);
    Little32* const firstOf = numbers(16 + std::uint64_t{filters} * 8);
    Little32* const chain = firstOf + buckets;
    for (std::size_t index = 0; index < found.size(); ++index)
    {
        const std::uint32_t value = hash(plainName(*found[index]));
        Little64& word = filter[value / 64 % filters];
        word =
            word | std::uint64_t{1} << value % 64 | std::uint64_t{1} << (value >> FilterShift) % 64;
        const std::uint32_t bucket = value % buckets;
        if (firstOf[bucket] == 0)
        {
            firstOf[bucket] = static_cast<std::uint32_t>(table.firstFound + 1 + index);
        }
        const bool isLast =
            index + 1 == found.size() || hash(plainName(*found[index + 1])) % buckets != bucket;
        chain[index] = (value & ~std::uint32_t{1}) | (isLast ? 1 : 0);
    }
}

SymbolVersions::SymbolVersions()
    : Chunk(".gnu.version", SectionType::VersionNumbers, elf::Loaded, 2)
{
    entrySize = 2;
}

void SymbolVersions::measure(Link& link)
{
    const bool hasVersions = !link.neededVersions.empty() || !link.versionScript.names.empty();
    size = hasVersions ? (link.dynamicSymbols->symbols.size() + 1) * 2 : 0;
    linkedTo = link.dynamicSymbols;
}

void SymbolVersions::write(Link& link, std::span<std::uint8_t> output)
{
    for (std::size_t index = 0; index < link.dynamicSymbols->symbols.size(); ++index)
    {
        const Symbol& symbol = *link.dynamicSymbols->symbols[index];
        std::uint16_t version = symbol.version;
        if (symbol.file != nullptr && symbol.file->isShared)
        {
            const auto& library = static_cast<const SharedFile&>(*symbol.file);
            const auto known =
                link.neededVersions.find(std::pair(&library, library.versionOf(symbol.index)));
            version = known != link.neededVersions.end() ? known->second : elf::GlobalVersion;
        }
        const Little16 bytes = version;
        std::memcpy(output.data() + (index + 1) * 2, &bytes, sizeof(bytes));
    }
}

VersionNeeds::VersionNeeds() : Chunk(".gnu.version_r", SectionType::VersionNeeds, elf::Loaded, 8) {}

void VersionNeeds::measure(Link& link)
{
    // Finds the versions of each library in the order of the libraries.
    std::vector<std::pair<const SharedFile*, std::vector<std::uint16_t>>> needs;
    needs.reserve(link.libraries.size());
    for (const std::unique_ptr<SharedFile>& library : link.libraries)
    {
        needs.emplace_back(library.get(), std::vector<std::uint16_t>());
    }
    for (const Symbol* const symbol : link.dynamicSymbols->symbols)
    {
        if (symbol->file == nullptr || !symbol->file->isShared)
        {
            continue;
        }
        const auto& library = static_cast<const SharedFile&>(*symbol->file);
        const std::uint16_t version = library.versionOf(symbol->index);
        if (version > elf::GlobalVersion && version < library.versionNames.size() &&
            link.neededVersions.try_emplace({&library, version}, std::uint16_t{0}).second)
        {
            std::ranges::find(needs, &library, [](const auto& need)
            {
                return need.first;
            })->second.push_back(version);
        }
    }
    std::erase_if(needs, [](const auto& need) { return need.second.empty(); });
    auto next = static_cast<std::uint16_t>(link.versionScript.names.size() + 2);
    object::ByteWriter writer;
    for (std::size_t index = 0; index < needs.size(); ++index)
    {
        auto& [library, versions] = needs[index];
        std::ranges::sort(versions);
        const std::uint64_t entryLength =
            sizeof(elf::VersionNeed) + versions.size() * sizeof(elf::NeededVersion);
        const bool isLast = index + 1 == needs.size();
        writer.writeEntry(
            elf::VersionNeed{.count = static_cast<std::uint16_t>(versions.size()),
                             .file = link.dynamicNames->add(library->libraryName),
                             .versions = static_cast<std::uint32_t>(sizeof(elf::VersionNeed)),
                             .next = isLast ? 0 : static_cast<std::uint32_t>(entryLength)});
        for (const std::uint16_t version : versions)
        {
            const std::string_view versionName = library->versionNames[version];
            link.neededVersions[{library, version}] = next;
            writer.writeEntry(elf::NeededVersion{
                .hash = oldHash(versionName),
                .number = next++,
                .name = link.dynamicNames->add(versionName),
                .next = version == versions.back()
                            ? 0
                            : static_cast<std::uint32_t>(sizeof(elf::NeededVersion))});
        }
    }
    content = std::move(writer.bytes);
    size = content.size();
    linkedTo = link.dynamicNames;
    info = static_cast<std::uint32_t>(needs.size());
}

void VersionNeeds::write(Link& /*link*/, std::span<std::uint8_t> output)
{
    std::ranges::copy(content, output.begin());
}

VersionDefinitions::VersionDefinitions()
    : Chunk(".gnu.version_d", SectionType::VersionDefinitions, elf::Loaded, 8)
{}

void VersionDefinitions::measure(Link& link)
{
    const VersionScript& script = link.versionScript;
    if (script.names.empty())
    {
        return;
    }
    object::ByteWriter writer;
    const auto add = [&](std::string_view versionName, std::uint16_t versionNumber,
                         std::string_view parent, bool isLast)
    {
        const std::uint16_t names = parent.empty() ? 1 : 2;
        const std::uint64_t entryLength =
            sizeof(elf::VersionDefinition) + names * sizeof(elf::VersionName);
        writer.writeEntry(elf::VersionDefinition{
            .flags = static_cast<std::uint16_t>(versionNumber == elf::GlobalVersion ? 1 : 0),
            .number = versionNumber,
            .nameCount = names,
            .hash = oldHash(versionName),
            .names = static_cast<std::uint32_t>(sizeof(elf::VersionDefinition)),
            .next = isLast ? 0 : static_cast<std::uint32_t>(entryLength)});
        writer.writeEntry(elf::VersionName{
            .name = link.dynamicNames->add(versionName),
            .next = parent.empty() ? 0 : static_cast<std::uint32_t>(sizeof(elf::VersionName))});
        if (!parent.empty())
        {
            writer.writeEntry(elf::VersionName{.name = link.dynamicNames->add(parent)});
        }
    };
    add(link.options.libraryName, elf::GlobalVersion, {}, false);
    for (std::size_t index = 0; index < script.names.size(); ++index)
    {
        const std::uint16_t parent = script.parents[index];
        add(script.names[index], static_cast<std::uint16_t>(index + 2),
            parent == 0 ? std::string_view() : std::string_view(script.names[parent - 2]),
            index + 1 == script.names.size());
    }
    content = std::move(writer.bytes);
    size = content.size();
    linkedTo = link.dynamicNames;
    info = static_cast<std::uint32_t>(script.names.size() + 1);
}

void VersionDefinitions::write(Link& /*link*/, std::span<std::uint8_t> output)
{
    std::ranges::copy(content, output.begin());
}

DynamicSection::DynamicSection()
    : Chunk(".dynamic", SectionType::Dynamic, elf::Loaded | elf::Writable, 8)
{
    entrySize = sizeof(elf::DynamicEntry);
    isReadOnlyAfterStart = true;
}

std::vector<elf::DynamicEntry> DynamicSection::entries(Link& link)
{
    using Tag = elf::DynamicTag;
    std::vector<elf::DynamicEntry> list;
    const auto add = [&](Tag tag, std::uint64_t value)
    { list.push_back({.tag = tag, .value = value}); };
    const auto addChunk = [&](Tag place, Tag length, const Chunk* chunk)
    {
        if (chunk != nullptr && chunk->size != 0)
        {
            add(place, chunk->address);
            add(length, chunk->size);
        }
    };
    const LinkOptions& options = link.options;
    for (const std::unique_ptr<SharedFile>& library : link.libraries)
    {
        add(Tag::Needed, link.dynamicNames->add(library->libraryName));
    }
    if (link.isShared() && !options.libraryName.empty())
    {
        add(Tag::LibraryName, link.dynamicNames->add(options.libraryName));
    }
    if (!options.searchPaths.empty())
    {
        std::string paths;
        for (const std::string& path : options.searchPaths)
        {
            paths += (paths.empty() ? "" : ":") + path;
        }
        add(Tag::SearchPaths, link.dynamicNames->add(paths));
    }
    for (const auto& [name, tag] :
         {std::pair(&options.start, Tag::Start), std::pair(&options.finish, Tag::Finish)})
    {
        const Symbol* const symbol = link.symbols.find(*name);
        if (symbol != nullptr && symbol->section != nullptr)
        {
            add(tag, symbol->address());
        }
    }
    if (!link.isShared())
    {
        addChunk(Tag::PreinitArray, Tag::PreinitArraySize, link.findChunk(".preinit_array"));
        add(Tag::Debug, 0);
    }
    addChunk(Tag::InitArray, Tag::InitArraySize, link.findChunk(".init_array"));
    addChunk(Tag::FiniArray, Tag::FiniArraySize, link.findChunk(".fini_array"));
    add(Tag::GnuHash, link.symbolHashes->address);
    add(Tag::Symbols, link.dynamicSymbols->address);
    add(Tag::SymbolSize, sizeof(elf::SymbolEntry));
    add(Tag::Names, link.dynamicNames->address);
    add(Tag::NamesSize, link.dynamicNames->size);
    addChunk(Tag::Relocations, Tag::RelocationsSize, link.dynamicRelocations);
    if (link.dynamicRelocations->size != 0)
    {
        add(Tag::RelocationSize, sizeof(elf::RelocationEntry));
        add(Tag::RelativeCount, link.dynamicRelocations->relativeCount);
    }
    if (link.symbolVersions->size != 0)
    {
        add(Tag::VersionNumbers, link.symbolVersions->address);
    }
    if (link.versionNeeds->size != 0)
    {
        add(Tag::VersionNeeds, link.versionNeeds->address);
        add(Tag::VersionNeedCount, link.versionNeeds->info);
    }
    if (link.versionDefinitions->size != 0)
    {
        add(Tag::VersionDefinitions, link.versionDefinitions->address);
        add(Tag::VersionDefinitionCount, link.versionDefinitions->info);
    }
    const bool usesStaticThreads =
        link.isShared() && std::ranges::any_of(link.symbolEntries, [](const SymbolEntries& entry)
    { return entry.threadOffset != SymbolEntries::none; });
    constexpr std::uint64_t symbolic = 2;
    constexpr std::uint64_t bindNow = 8;
    constexpr std::uint64_t staticThreads = 0x10;
    add(Tag::Flags,
        bindNow | (options.bindsLocally ? symbolic : 0) | (usesStaticThreads ? staticThreads : 0));
    constexpr std::uint64_t now = 1;
    constexpr std::uint64_t isProgram = 0x08000000;
    add(Tag::MoreFlags, now | (options.output == OutputKind::PositionIndependent ? isProgram : 0));
    add(Tag::End, 0);
    return list;
}

void DynamicSection::measure(Link& link)
{
    size = entries(link).size() * entrySize;
    linkedTo = link.dynamicNames;
}

void DynamicSection::write(Link& link, std::span<std::uint8_t> output)
{
    const std::vector<elf::DynamicEntry> list = entries(link);
    std::memcpy(output.data(), list.data(), list.size() * sizeof(elf::DynamicEntry));
}

} // namespace blitz::link
