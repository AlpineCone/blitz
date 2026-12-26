#include "link/state.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <utility>

// The data that debuggers and exceptions use to leave a function.
namespace blitz::link
{

UnwindData::UnwindData() : Chunk(".eh_frame", elf::SectionType::Content, elf::Loaded, 8) {}

namespace
{

[[nodiscard]] std::string_view textOf(const UnwindEntry& entry)
{
    return {reinterpret_cast<const char*>(entry.content.data()), entry.content.size()};
}

// Whether two entries are equal, including what they refer to.
[[nodiscard]] bool areEqual(const ObjectFile& leftFile, const UnwindEntry& left,
                            const ObjectFile& rightFile, const UnwindEntry& right)
{
    return textOf(left) == textOf(right) &&
           std::ranges::equal(left.relocations, right.relocations,
                              [&](const elf::RelocationEntry& one, const elf::RelocationEntry& two)
    {
        return one.offset - left.inputOffset == two.offset - right.inputOffset &&
               one.type == two.type && one.addend == two.addend &&
               &leftFile.symbolOf(one) == &rightFile.symbolOf(two);
    });
}

} // namespace

void UnwindData::measure(Link& link)
{
    struct Leader
    {
        const ObjectFile* file;
        const UnwindEntry* entry;
    };

    std::unordered_multimap<std::uint64_t, Leader> leaders;
    for (const std::unique_ptr<ObjectFile>& object : link.objects)
    {
        for (UnwindEntry& entry : object->unwindCommons)
        {
            if (!entry.isAlive)
            {
                continue;
            }
            const std::uint64_t hash = hashValue(textOf(entry));
            const auto [first, last] = leaders.equal_range(hash);
            const auto known = std::find_if(first, last, [&](const auto& leader)
            { return areEqual(*leader.second.file, *leader.second.entry, *object, entry); });
            if (known != last)
            {
                entry.leader = known->second.entry;
                continue;
            }
            entry.outputOffset = size;
            size += entry.content.size();
            leaders.emplace(hash, Leader{object.get(), &entry});
        }
    }
    for (const std::unique_ptr<ObjectFile>& object : link.objects)
    {
        for (UnwindEntry& entry : object->unwindEntries)
        {
            if (entry.isAlive)
            {
                entry.outputOffset = size;
                size += entry.content.size();
                ++functionCount;
            }
        }
    }
    // Ends with an entry without content.
    size += size == 0 ? 0 : 4;
}

void UnwindData::writeEntry(Link& link, const ObjectFile& file, const UnwindEntry& entry,
                            std::span<std::uint8_t> output, std::uint64_t address)
{
    const std::span<std::uint8_t> place = output.subspan(entry.outputOffset, entry.content.size());
    std::ranges::copy(entry.content, place.begin());
    link.machine.relocate(link,
                          {.file = file,
                           .section = *entry.section,
                           .relocations = entry.relocations,
                           .content = entry.content,
                           .skipped = entry.inputOffset,
                           .address = address + entry.outputOffset},
                          place);
}

void UnwindData::write(Link& link, std::span<std::uint8_t> output)
{
    link.forEachObject([&](const ObjectFile& file)
    {
        for (const UnwindEntry& entry : file.unwindCommons)
        {
            if (entry.isAlive && entry.leader == nullptr)
            {
                writeEntry(link, file, entry, output, address);
            }
        }
        for (const UnwindEntry& entry : file.unwindEntries)
        {
            if (!entry.isAlive)
            {
                continue;
            }
            writeEntry(link, file, entry, output, address);
            const UnwindEntry& own = file.unwindCommons[entry.common];
            const UnwindEntry& common = own.leader != nullptr ? *own.leader : own;
            const Little32 distance =
                static_cast<std::uint32_t>(entry.outputOffset + 4 - common.outputOffset);
            std::memcpy(output.data() + entry.outputOffset + 4, &distance, sizeof(distance));
        }
    });
}

UnwindTable::UnwindTable() : Chunk(".eh_frame_hdr", elf::SectionType::Content, elf::Loaded, 4) {}

namespace
{

constexpr std::uint64_t TableStart = 12;

struct TableItem
{
    std::int32_t function; // Both count from the start of the table.
    std::int32_t entry;
};

} // namespace

void UnwindTable::measure(Link& link)
{
    size = link.unwindData->functionCount == 0
               ? 0
               : TableStart + std::uint64_t{link.unwindData->functionCount} * 8;
}

void UnwindTable::write(Link& link, std::span<std::uint8_t> output)
{
    std::vector<TableItem> items;
    items.reserve(link.unwindData->functionCount);
    for (const std::unique_ptr<ObjectFile>& object : link.objects)
    {
        for (const UnwindEntry& entry : object->unwindEntries)
        {
            if (!entry.isAlive)
            {
                continue;
            }
            const elf::RelocationEntry& start = entry.relocations.front();
            const std::uint64_t function = object->symbolOf(start).address() +
                                           static_cast<std::uint64_t>(std::int64_t{start.addend});
            items.push_back({.function = static_cast<std::int32_t>(function - address),
                             .entry = static_cast<std::int32_t>(link.unwindData->address +
                                                                entry.outputOffset - address)});
        }
    }
    std::ranges::sort(items, {}, &TableItem::function);
    // The version, and how the three parts that follow are encoded.
    constexpr std::array<std::uint8_t, 4> header = {1, 0x1b, 0x03, 0x3b};
    std::ranges::copy(header, output.begin());
    const auto put = [&](std::uint64_t offset, std::uint64_t value)
    {
        const Little32 bytes = static_cast<std::uint32_t>(value);
        std::memcpy(output.data() + offset, &bytes, sizeof(bytes));
    };
    put(4, link.unwindData->address - (address + 4));
    put(8, items.size());
    for (std::size_t index = 0; index < items.size(); ++index)
    {
        put(TableStart + index * 8, static_cast<std::uint32_t>(items[index].function));
        put(TableStart + index * 8 + 4, static_cast<std::uint32_t>(items[index].entry));
    }
}

} // namespace blitz::link
