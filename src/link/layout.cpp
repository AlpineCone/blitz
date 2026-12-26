#include "link/state.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>
#include <utility>

// Decides where everything is in memory and in the file, and writes it.
namespace blitz::link
{

using elf::SectionType;
using elf::SegmentHeader;
using elf::SegmentType;

namespace
{

// The groups with equal permissions, in the order of the file.
enum class Region : std::uint8_t
{
    ReadOnly,
    Code,
    ReadOnlyAfterStart,
    Data,
    NotLoaded
};

[[nodiscard]] Region regionOf(const Chunk& chunk)
{
    return !chunk.isLoaded()                      ? Region::NotLoaded
           : (chunk.flags & elf::Executable) != 0 ? Region::Code
           : (chunk.flags & elf::Writable) == 0   ? Region::ReadOnly
           : chunk.isReadOnlyAfterStart           ? Region::ReadOnlyAfterStart
                                                  : Region::Data;
}

// Names with a place of their own in their region. The others are in the middle.
constexpr std::array<std::string_view, 13> FirstNames = {
    ".interp",        ".note.gnu.build-id", ".gnu.hash", ".dynsym", ".dynstr", ".gnu.version",
    ".gnu.version_d", ".gnu.version_r",     ".rela.dyn", ".init",   ".plt",    ".tdata",
    ".tbss"};
constexpr std::array<std::string_view, 6> LastNames = {
    ".gcc_except_table", ".eh_frame_hdr", ".eh_frame", ".fini", ".dynamic", ".got"};

[[nodiscard]] int placeOf(const Chunk& chunk)
{
    constexpr int middle = 100;
    if (!chunk.isLoaded())
    {
        // Debug information first, because it is only read when someone asks for it.
        return chunk.name == ".symtab"     ? middle + 1
               : chunk.name == ".strtab"   ? middle + 2
               : chunk.name == ".shstrtab" ? middle + 3
                                           : middle;
    }
    if (const auto found = std::ranges::find(FirstNames, chunk.name); found != FirstNames.end())
    {
        return static_cast<int>(found - FirstNames.begin());
    }
    // Zeros that are not in the file come after everything that is.
    if (!chunk.isInFile())
    {
        return middle * 2;
    }
    if (const auto found = std::ranges::find(LastNames, chunk.name); found != LastNames.end())
    {
        return middle + 1 + static_cast<int>(found - LastNames.begin());
    }
    // Notes with the same alignment are neighbors, so that one segment covers them.
    return chunk.type == SectionType::Note
               ? static_cast<int>(FirstNames.size()) + (chunk.alignment == 8 ? 1 : 0)
               : middle;
}

// The segments that contain sections, each with the range of its chunks.
struct LoadedRange
{
    std::size_t first;
    std::size_t last; // After the range.
};

// Everything has to fit into the address space of a program.
constexpr std::uint64_t LargestImage = std::uint64_t{1} << 46;

void checkSize(Link& link, const Chunk& chunk)
{
    if (chunk.size > LargestImage)
    {
        link.problems.add(std::format("the section `{}` is too large", chunk.name));
    }
}

class Layout
{
public:
    explicit Layout(Link& state) : link(state) {}

    void run()
    {
        prepareChunks();
        if (link.chunks.size() >= elf::FirstReservedSection)
        {
            link.problems.add("the output has too many sections");
        }
        if (link.problems.any())
        {
            return;
        }
        findLoadedRanges();
        std::uint64_t segmentCount = loaded.size();
        for (const bool isPresent :
             {true, hasPart(".interp"), link.needsDynamicSection(), hasPart(".dynamic"),
              hasThreadData(), hasPart(".eh_frame_hdr"), hasRegion(Region::ReadOnlyAfterStart)})
        {
            segmentCount += isPresent ? 1U : 0U;
        }
        segmentCount += countNotes();
        link.headerSize = sizeof(elf::FileHeader) + segmentCount * sizeof(SegmentHeader);
        assignLoaded();
        addSpecialSegments();
        check(link.segments.size() == segmentCount, "the number of segments was wrong");
        assignOthers();
    }

private:
    void prepareChunks()
    {
        for (Chunk* const chunk : link.chunks)
        {
            // These depend on the others.
            if (chunk != link.dynamicNames && chunk != link.symbolVersions &&
                chunk != link.unwindTable && chunk != link.dynamicSection &&
                chunk != link.dynamicRelocations)
            {
                chunk->measure(link);
                checkSize(link, *chunk);
            }
        }
        std::erase_if(link.chunks, [&](const Chunk* chunk)
        {
            return chunk->size == 0 && chunk != link.dynamicNames && chunk != link.symbolVersions &&
                   chunk != link.unwindTable && chunk != link.dynamicSection &&
                   chunk != link.dynamicRelocations;
        });
        for (Chunk* const chunk : std::initializer_list<Chunk*>{
                 link.symbolVersions, link.unwindTable, link.dynamicRelocations,
                 link.dynamicSection, link.dynamicNames})
        {
            if (chunk != nullptr)
            {
                chunk->measure(link);
            }
        }
        std::erase_if(link.chunks, [](const Chunk* chunk) { return chunk->size == 0; });
        std::ranges::stable_sort(link.chunks, {}, [](const Chunk* chunk)
        { return std::pair(regionOf(*chunk), placeOf(*chunk)); });
        // The start of all thread-local data has the alignment that any of it needs.
        std::uint64_t threadAlignment = 1;
        std::uint32_t number = 0;
        for (Chunk* const chunk : link.chunks)
        {
            chunk->number = ++number;
            threadAlignment = chunk->isThreadLocal() ? std::max(threadAlignment, chunk->alignment)
                                                     : threadAlignment;
        }
        const auto first = std::ranges::find_if(link.chunks, &Chunk::isThreadLocal);
        if (first != link.chunks.end())
        {
            (*first)->alignment = threadAlignment;
        }
    }

    [[nodiscard]] bool hasPart(std::string_view name) const
    {
        return link.findChunk(name) != nullptr;
    }

    [[nodiscard]] bool hasRegion(Region region) const
    {
        return std::ranges::contains(link.chunks, region,
                                     [](const Chunk* chunk) { return regionOf(*chunk); });
    }

    [[nodiscard]] bool hasThreadData() const
    {
        return std::ranges::any_of(link.chunks,
                                   [](const Chunk* chunk) { return chunk->isThreadLocal(); });
    }

    [[nodiscard]] bool startsNote(std::size_t index) const
    {
        const auto isNote = [&](std::size_t position)
        {
            return link.chunks[position]->type == SectionType::Note &&
                   link.chunks[position]->isLoaded();
        };
        return isNote(index) &&
               (index == 0 || !isNote(index - 1) ||
                link.chunks[index]->alignment != link.chunks[index - 1]->alignment);
    }

    [[nodiscard]] std::uint64_t countNotes() const
    {
        std::uint64_t count = 0;
        for (std::size_t index = 0; index < link.chunks.size(); ++index)
        {
            count += startsNote(index) ? 1U : 0U;
        }
        return count;
    }

    void findLoadedRanges()
    {
        // The headers are always loaded, even if nothing else is read-only.
        loaded.push_back({0, 0});
        Region region = Region::ReadOnly;
        for (std::size_t index = 0; index < link.chunks.size(); ++index)
        {
            const Region own = regionOf(*link.chunks[index]);
            if (own == Region::NotLoaded)
            {
                break;
            }
            if (own != region)
            {
                loaded.push_back({index, index});
                region = own;
            }
            loaded.back().last = index + 1;
        }
    }

    void assignLoaded()
    {
        const std::uint64_t pageSize = link.machine.pageSize;
        std::uint64_t address = link.canMove() ? 0 : link.options.imageBase;
        std::uint64_t offset = 0;
        for (std::size_t position = 0; position < loaded.size(); ++position)
        {
            const LoadedRange range = loaded[position];
            const std::span chunks =
                std::span(link.chunks).subspan(range.first, range.last - range.first);
            std::uint64_t alignment = pageSize;
            for (const Chunk* const chunk : chunks)
            {
                alignment = std::max(alignment, chunk->alignment);
            }
            if (position != 0)
            {
                // The next page, but the same place in it as in the file. So the file needs no
                // space in between.
                address = alignTo(address, pageSize) + offset % pageSize;
                // A larger alignment than a page needs a matching place in the file.
                const std::uint64_t needed = chunks.front()->alignment;
                const std::uint64_t padding = alignTo(address, needed) - address;
                address += padding;
                offset += padding;
                if (alignment > pageSize)
                {
                    offset += (address - offset) % alignment;
                }
            }
            SegmentHeader segment{.type = SegmentType::Load,
                                  .flags =
                                      position == 0 ? elf::MayRead : chunks.front()->permissions(),
                                  .offset = offset,
                                  .address = address,
                                  .physicalAddress = address,
                                  .alignment = alignment};
            const std::uint64_t start = address;
            const std::uint64_t startOffset = offset;
            if (position == 0)
            {
                address += link.headerSize;
                offset += link.headerSize;
            }
            for (Chunk* const chunk : chunks)
            {
                if (chunk->isThreadLocal() && !chunk->isInFile())
                {
                    // Every thread gets its own copy, so the program itself has none.
                    chunk->address = alignTo(std::max(address, threadEnd), chunk->alignment);
                    chunk->fileOffset = offset;
                    threadEnd = chunk->address + chunk->size;
                    continue;
                }
                address = alignTo(address, chunk->alignment);
                chunk->address = address;
                chunk->fileOffset = chunk->isInFile() ? startOffset + (address - start) : offset;
                address += chunk->size;
                if (chunk->isInFile())
                {
                    offset = startOffset + (address - start);
                }
            }
            segment.fileSize = offset - startOffset;
            segment.memorySize = address - start;
            if (!chunks.empty() && regionOf(*chunks.front()) == Region::ReadOnlyAfterStart)
            {
                // The loader protects whole pages.
                address = alignTo(address, pageSize);
                segment.memorySize = address - start;
                SegmentHeader protection = segment;
                protection.type = SegmentType::ReadOnlyAfterStart;
                protection.flags = elf::MayRead;
                protection.alignment = std::uint64_t{1};
                special.push_back(protection);
            }
            link.segments.push_back(segment);
        }
        endOffset = offset;
    }

    void addSegment(SegmentType type, const Chunk& first, const Chunk& last)
    {
        const std::uint64_t fileEnd =
            last.isInFile() ? last.fileOffset + last.size : last.fileOffset;
        link.segments.push_back({.type = type,
                                 .flags = first.permissions(),
                                 .offset = first.fileOffset,
                                 .address = first.address,
                                 .physicalAddress = first.address,
                                 .fileSize = fileEnd - first.fileOffset,
                                 .memorySize = last.address + last.size - first.address,
                                 .alignment = std::max(first.alignment, last.alignment)});
    }

    void addSpecialSegments()
    {
        std::vector<SegmentHeader> loads = std::move(link.segments);
        link.segments.clear();
        if (link.needsDynamicSection())
        {
            // Has to come before the others.
            const std::uint64_t size = link.headerSize - sizeof(elf::FileHeader);
            const std::uint64_t address = loads.front().address + sizeof(elf::FileHeader);
            link.segments.push_back({.type = SegmentType::Headers,
                                     .offset = std::uint64_t{sizeof(elf::FileHeader)},
                                     .address = address,
                                     .physicalAddress = address,
                                     .fileSize = size,
                                     .memorySize = size,
                                     .alignment = std::uint64_t{8}});
        }
        if (const Chunk* const path = link.findChunk(".interp"))
        {
            addSegment(SegmentType::Interpreter, *path, *path);
        }
        link.segments.insert(link.segments.end(), loads.begin(), loads.end());
        if (const Chunk* const dynamic = link.findChunk(".dynamic"))
        {
            addSegment(SegmentType::Dynamic, *dynamic, *dynamic);
        }
        for (std::size_t index = 0; index < link.chunks.size(); ++index)
        {
            if (startsNote(index))
            {
                std::size_t last = index;
                while (last + 1 < link.chunks.size() &&
                       link.chunks[last + 1]->type == SectionType::Note &&
                       link.chunks[last + 1]->isLoaded() && !startsNote(last + 1))
                {
                    ++last;
                }
                addSegment(SegmentType::Note, *link.chunks[index], *link.chunks[last]);
            }
        }
        const auto isThreadLocal = [](const Chunk* chunk) { return chunk->isThreadLocal(); };
        const auto first = std::ranges::find_if(link.chunks, isThreadLocal);
        if (first != link.chunks.end())
        {
            const auto last = std::ranges::find_last_if(link.chunks, isThreadLocal).begin();
            addSegment(SegmentType::Thread, **first, **last);
            SegmentHeader& segment = link.segments.back();
            for (auto chunk = first; chunk <= last; ++chunk)
            {
                segment.alignment = std::max<std::uint64_t>(segment.alignment, (*chunk)->alignment);
            }
            segment.flags = elf::MayRead;
            link.threadSegment = segment;
        }
        if (const Chunk* const table = link.findChunk(".eh_frame_hdr"))
        {
            addSegment(SegmentType::UnwindTable, *table, *table);
        }
        const bool isExecutable = link.options.hasExecutableStack ||
                                  std::ranges::any_of(link.objects, [](const auto& object)
        { return object->needsExecutableStack; });
        link.segments.push_back(
            {.type = SegmentType::Stack,
             .flags = elf::MayRead | elf::MayWrite | (isExecutable ? elf::MayExecute : 0)});
        link.segments.insert(link.segments.end(), special.begin(), special.end());
    }

    void assignOthers()
    {
        std::uint64_t offset = endOffset;
        for (Chunk* const chunk : link.chunks)
        {
            if (!chunk->isLoaded())
            {
                offset = alignTo(offset, chunk->alignment);
                chunk->fileOffset = offset;
                offset += chunk->size;
            }
        }
        link.sectionOffset = alignTo(offset, 8);
        link.fileSize = link.hasSectionTable() ? link.sectionOffset + (link.chunks.size() + 1) *
                                                                          sizeof(elf::SectionHeader)
                                               : offset;
        if (link.fileSize > link.options.largestFile)
        {
            link.problems.add(std::format("the output would have {} bytes", link.fileSize));
        }
    }

    Link& link;
    std::vector<LoadedRange> loaded;
    std::vector<SegmentHeader> special;
    std::uint64_t threadEnd = 0;
    std::uint64_t endOffset = 0; // Of the parts that are loaded.
};

void writeHeaders(Link& link)
{
    const Symbol* const entry = link.symbols.find(link.options.entry);
    elf::FileHeader header{
        .type = link.canMove() ? elf::FileType::Shared : elf::FileType::Executable,
        .machine = link.machine.number,
        .entry = entry != nullptr && !entry->isImported ? link.visibleAddress(*entry) : 0,
        .segmentOffset = std::uint64_t{sizeof(elf::FileHeader)},
        .segmentCount = static_cast<std::uint16_t>(link.segments.size())};
    if (link.hasSectionTable())
    {
        std::vector<elf::SectionHeader> headers(link.chunks.size() + 1);
        std::uint32_t name = 1;
        const Chunk& names = *link.findChunk(".shstrtab");
        for (const Chunk* const chunk : link.chunks)
        {
            headers[chunk->number] = {.name = name,
                                      .type = chunk->type,
                                      .flags = chunk->flags,
                                      .address = chunk->address,
                                      .offset = chunk->fileOffset,
                                      .size = chunk->size,
                                      .link =
                                          chunk->linkedTo != nullptr ? chunk->linkedTo->number : 0,
                                      .info = chunk->info,
                                      .alignment = chunk->alignment,
                                      .entrySize = chunk->entrySize};
            std::ranges::copy(chunk->name, link.output.begin() + static_cast<std::ptrdiff_t>(
                                                                     names.fileOffset + name));
            name += static_cast<std::uint32_t>(chunk->name.size() + 1);
        }
        std::memcpy(link.output.data() + link.sectionOffset, headers.data(),
                    headers.size() * sizeof(elf::SectionHeader));
        header.sectionOffset = link.sectionOffset;
        header.sectionCount = static_cast<std::uint16_t>(headers.size());
        header.nameSection = static_cast<std::uint16_t>(names.number);
    }
    std::memcpy(link.output.data(), &header, sizeof(header));
    std::memcpy(link.output.data() + sizeof(header), link.segments.data(),
                link.segments.size() * sizeof(SegmentHeader));
}

} // namespace

std::uint16_t Link::sectionNumberOf(const Symbol& symbol) const
{
    const Chunk* const chunk = symbol.piece != nullptr     ? symbol.piece->parent
                               : symbol.copy != nullptr    ? symbol.copy
                               : symbol.section != nullptr ? symbol.section->output
                                                           : nullptr;
    return chunk != nullptr ? static_cast<std::uint16_t>(chunk->number) : elf::AbsoluteSection;
}

void assignAddresses(Link& link)
{
    if (link.hasSectionTable())
    {
        auto* const names = link.addChunk<NameSection>(".shstrtab");
        names->size = 1;
        for (const Chunk* const chunk : link.chunks)
        {
            names->size += chunk->name.size() + 1;
        }
    }
    Layout(link).run();
}

void writeFile(Link& link)
{
    writeHeaders(link);
    link.inParallel(link.chunks.size(), [&](std::size_t index)
    {
        Chunk& chunk = *link.chunks[index];
        if (chunk.isInFile())
        {
            chunk.write(link, link.output.subspan(chunk.fileOffset, chunk.size));
        }
    });
    if (link.dynamicRelocations->size != 0)
    {
        link.dynamicRelocations->sort(link);
    }
    if (link.buildId != nullptr)
    {
        link.buildId->complete(link);
    }
}

} // namespace blitz::link
