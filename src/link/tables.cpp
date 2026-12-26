#include "link/tables.hpp"

#include "link/state.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace blitz::link
{

using elf::SectionType;

namespace
{

template <typename Entry>
void putEntry(std::span<std::uint8_t> output, std::uint64_t offset, const Entry& entry)
{
    static_assert(alignof(Entry) == 1);
    std::memcpy(output.data() + offset, &entry, sizeof(Entry));
}

constexpr std::uint64_t EntrySize = 8;

} // namespace

AddressTable::AddressTable()
    : Chunk(".got", SectionType::Content, elf::Loaded | elf::Writable, EntrySize)
{
    entrySize = EntrySize;
    isReadOnlyAfterStart = true;
}

std::uint32_t AddressTable::reserve(std::uint32_t entries)
{
    const auto first = static_cast<std::uint32_t>(size / EntrySize);
    size += entries * EntrySize;
    return first;
}

std::vector<TableEntry> AddressTable::entries(const Link& link) const
{
    using Kind = TableEntry::Kind;
    const Machine::DynamicTypes& types = link.machine.dynamicTypes;
    std::vector<TableEntry> list;
    const auto addConstant = [&](std::uint32_t entry, std::uint64_t value)
    { list.push_back({.entry = entry, .kind = Kind::Constant, .value = value}); };
    const auto addSymbolic = [&](std::uint32_t entry, std::uint32_t dynamicType,
                                 const Symbol* symbol, std::uint64_t value)
    {
        list.push_back({.entry = entry,
                        .kind = Kind::Symbolic,
                        .value = value,
                        .type = dynamicType,
                        .symbol = symbol});
    };
    for (const Symbol* const symbol : link.listedSymbols)
    {
        const SymbolEntries& known = link.entriesOf(*symbol);
        const bool isImported = symbol->isImported;
        const Symbol* const target = isImported ? symbol : nullptr;
        // Where a thread-local variable of this file is among all of them.
        const std::uint64_t position =
            isImported ? 0 : symbol->address() - link.threadSegment.address;
        if (known.address != SymbolEntries::none)
        {
            if (isImported)
            {
                addSymbolic(known.address, types.tableEntry, symbol, 0);
            }
            else
            {
                const bool isMoving = link.canMove() && !symbol->isAbsolute();
                list.push_back({.entry = known.address,
                                .kind = isMoving ? Kind::Relative : Kind::Constant,
                                .value = link.visibleAddress(*symbol),
                                .type = types.relative});
            }
        }
        if (known.jumpTarget != SymbolEntries::none && known.jumpTarget != known.address)
        {
            if (symbol->isIndirect())
            {
                list.push_back({.entry = known.jumpTarget,
                                .kind = Kind::Indirect,
                                .value = symbol->address(),
                                .type = types.indirect});
            }
            else
            {
                addSymbolic(known.jumpTarget, types.jumpTarget, symbol, 0);
            }
        }
        if (known.threadOffset != SymbolEntries::none)
        {
            if (isImported || link.isShared())
            {
                addSymbolic(known.threadOffset, types.threadOffset, target, position);
            }
            else
            {
                addConstant(known.threadOffset, link.machine.threadOffset(link, symbol->address()));
            }
        }
        if (known.threadPair != SymbolEntries::none)
        {
            addSymbolic(known.threadPair, types.threadModule, target, 0);
            if (isImported)
            {
                addSymbolic(known.threadPair + 1, types.threadPosition, target, 0);
            }
            else
            {
                addConstant(known.threadPair + 1, position);
            }
        }
        if (known.threadCall != SymbolEntries::none)
        {
            addSymbolic(known.threadCall, types.threadCall, target, position);
        }
    }
    if (moduleEntry != SymbolEntries::none)
    {
        addSymbolic(moduleEntry, types.threadModule, nullptr, 0);
    }
    return list;
}

void AddressTable::write(Link& link, std::span<std::uint8_t> output)
{
    const DynamicRelocations& dynamic = *link.dynamicRelocations;
    std::uint64_t relative = 0;
    std::uint64_t symbolic = dynamic.relativeCount;
    std::uint64_t indirect = dynamic.relativeCount + dynamic.symbolicCount;
    for (const TableEntry& entry : entries(link))
    {
        const std::uint64_t place = entryAddress(entry.entry);
        switch (entry.kind)
        {
        case TableEntry::Kind::Constant:
            putEntry(output, entry.entry * EntrySize, Little64(entry.value));
            break;
        case TableEntry::Kind::Relative:
            putEntry(output, entry.entry * EntrySize, Little64(entry.value));
            dynamic.put(link, relative++, place, entry.type, 0, entry.value);
            break;
        case TableEntry::Kind::Symbolic:
            dynamic.put(link, symbolic++, place, entry.type,
                        entry.symbol != nullptr ? link.entriesOf(*entry.symbol).dynamic : 0,
                        entry.value);
            break;
        case TableEntry::Kind::Indirect:
            putEntry(output, entry.entry * EntrySize, Little64(entry.value));
            dynamic.put(link, indirect++, place, entry.type, 0, entry.value);
            break;
        }
    }
    for (const CopiedData* const copies : {link.copies, link.readOnlyCopies})
    {
        for (const Symbol* const symbol : copies->symbols)
        {
            dynamic.put(link, symbolic++, symbol->address(), link.machine.dynamicTypes.copy,
                        link.entriesOf(*symbol).dynamic, 0);
        }
    }
}

JumpTable::JumpTable() : Chunk(".plt", SectionType::Content, elf::Loaded | elf::Executable, 16) {}

void JumpTable::measure(Link& /*link*/)
{
    size = symbols.size() * entrySize;
}

std::uint64_t JumpTable::entryAddress(std::uint32_t entry) const
{
    return address + entry * entrySize;
}

void JumpTable::write(Link& link, std::span<std::uint8_t> output)
{
    for (std::uint32_t index = 0; index < symbols.size(); ++index)
    {
        const std::uint32_t target = link.entriesOf(*symbols[index]).jumpTarget;
        link.machine.writeJump(output.subspan(index * entrySize, entrySize), entryAddress(index),
                               link.addresses->entryAddress(target));
    }
}

CopiedData::CopiedData(bool isReadOnly)
    : Chunk(isReadOnly ? ".bss.rel.ro" : ".copies", SectionType::Zero, elf::Loaded | elf::Writable)
{
    isReadOnlyAfterStart = isReadOnly;
}

std::uint64_t CopiedData::reserve(std::uint64_t bytes, std::uint64_t bytesAlignment)
{
    constexpr std::uint64_t tooLarge = std::uint64_t{1} << 62;
    if (bytes > tooLarge || size > tooLarge)
    {
        // Reported when the sizes of all sections are known.
        size = tooLarge;
        return 0;
    }
    const std::uint64_t offset = alignTo(size, bytesAlignment);
    size = offset + bytes;
    alignment = std::max(alignment, bytesAlignment);
    return offset;
}

DynamicRelocations::DynamicRelocations()
    : Chunk(".rela.dyn", SectionType::Relocations, elf::Loaded, 8)
{
    entrySize = sizeof(elf::RelocationEntry);
}

void DynamicRelocations::measure(Link& link)
{
    size = (relativeCount + symbolicCount + indirectCount) * entrySize;
    linkedTo = link.dynamicSymbols;
}

void DynamicRelocations::put(Link& link, std::uint64_t position, std::uint64_t place,
                             std::uint32_t kind, std::uint32_t symbol, std::uint64_t addend) const
{
    const elf::RelocationEntry entry{.offset = place,
                                     .type = kind,
                                     .symbol = symbol,
                                     .addend = static_cast<std::int64_t>(addend)};
    putEntry(link.output, fileOffset + position * entrySize, entry);
}

void DynamicRelocations::sort(Link& link) const
{
    // The loader remembers the last symbol that it found.
    auto* const entries = reinterpret_cast<elf::RelocationEntry*>(link.output.data() + fileOffset);
    std::ranges::sort(std::span(entries + relativeCount, symbolicCount), {},
                      [](const elf::RelocationEntry& entry)
    { return std::pair(std::uint32_t{entry.symbol}, std::uint64_t{entry.offset}); });
}

InterpreterPath::InterpreterPath() : Chunk(".interp", SectionType::Content, elf::Loaded) {}

void InterpreterPath::measure(Link& link)
{
    size = link.options.interpreter.size() + 1;
}

void InterpreterPath::write(Link& link, std::span<std::uint8_t> output)
{
    std::ranges::copy(link.options.interpreter, output.begin());
}

namespace
{

constexpr std::string_view NoteOwner("GNU\0", 4);
constexpr std::uint64_t IdStart = sizeof(elf::NoteHeader) + NoteOwner.size();
constexpr std::uint64_t IdSize = 20;

} // namespace

BuildId::BuildId() : Chunk(".note.gnu.build-id", SectionType::Note, elf::Loaded, 4)
{
    size = IdStart + IdSize;
}

void BuildId::write(Link& /*link*/, std::span<std::uint8_t> output)
{
    putEntry(output, 0,
             elf::NoteHeader{.nameSize = static_cast<std::uint32_t>(NoteOwner.size()),
                             .contentSize = static_cast<std::uint32_t>(IdSize),
                             .type = std::uint32_t{3}});
    std::ranges::copy(NoteOwner, output.begin() + sizeof(elf::NoteHeader));
}

void BuildId::complete(Link& link) const
{
    constexpr std::uint64_t blockSize = std::uint64_t{1} << 20;
    const std::string_view file(reinterpret_cast<const char*>(link.output.data()),
                                link.output.size());
    std::vector<std::uint64_t> hashes((file.size() + blockSize - 1) / blockSize);
    link.inParallel(hashes.size(), [&](std::size_t index)
    { hashes[index] = hashValue(file.substr(index * blockSize, blockSize)); });
    const std::uint64_t all = hashRange(std::span<const std::uint64_t>(hashes));
    const std::span<std::uint8_t> id = link.output.subspan(fileOffset + IdStart, IdSize);
    putEntry(id, 0, Little64(all));
    putEntry(id, 8, Little64(combineHash(all, 1)));
    putEntry(id, 16, Little32(static_cast<std::uint32_t>(combineHash(all, 2))));
}

} // namespace blitz::link
