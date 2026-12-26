#include "link/state.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

namespace blitz::link
{

using elf::SectionType;

namespace
{

// Compilers make one section per function or variable. These are joined under the first name
// that fits.
constexpr std::array<std::string_view, 15> CommonNames = {".text",
                                                          ".data.rel.ro",
                                                          ".data",
                                                          ".rodata",
                                                          ".bss.rel.ro",
                                                          ".bss",
                                                          ".tdata",
                                                          ".tbss",
                                                          ".init_array",
                                                          ".fini_array",
                                                          ".preinit_array",
                                                          ".ldata",
                                                          ".gcc_except_table",
                                                          ".lrodata",
                                                          ".lbss"};

[[nodiscard]] std::string_view outputName(const InputSection& section)
{
    const std::string_view name = section.name;
    if (!section.isLoaded())
    {
        return name;
    }
    for (const std::string_view common : CommonNames)
    {
        if (name.starts_with(common) &&
            (name.size() == common.size() || name[common.size()] == '.'))
        {
            return common;
        }
    }
    return name;
}

[[nodiscard]] bool canMerge(const InputSection& section)
{
    return (section.flags & elf::Mergeable) != 0 && !section.isWritable() &&
           section.type == SectionType::Content && section.relocations.empty() &&
           section.entrySize != 0 && section.size != 0 && section.size % section.entrySize == 0 &&
           section.size <= 0xffffffff;
}

// The end of a string with characters of the given size, after its terminating zero.
[[nodiscard]] std::size_t endOfString(std::string_view text, std::size_t start, std::size_t unit)
{
    if (unit == 1)
    {
        const std::size_t end = text.find('\0', start);
        return end == std::string_view::npos ? text.size() : end + 1;
    }
    for (std::size_t offset = start; offset + unit <= text.size(); offset += unit)
    {
        if (text.substr(offset, unit).find_first_not_of('\0') == std::string_view::npos)
        {
            return offset + unit;
        }
    }
    return text.size();
}

void splitSection(InputSection& section, MergedSection& merged, std::uint32_t& position)
{
    auto pieces = std::make_unique<SectionPieces>();
    pieces->parent = &merged;
    const std::string_view text(reinterpret_cast<const char*>(section.content.data()),
                                section.content.size());
    const bool isText = (section.flags & elf::Strings) != 0;
    const auto shift = static_cast<std::uint8_t>(std::countr_zero(section.alignment));
    std::size_t offset = 0;
    while (offset < text.size())
    {
        const std::size_t end =
            isText ? endOfString(text, offset, section.entrySize) : offset + section.entrySize;
        const std::string_view piece = text.substr(offset, end - offset);
        // Only the start of the section is known to have its full alignment.
        const auto pieceShift =
            offset == 0 ? shift
                        : std::min(shift, static_cast<std::uint8_t>(std::countr_zero(offset)));
        const std::uint64_t owner = std::uint64_t{section.file->number} << 32 | position++;
        pieces->offsets.push_back(static_cast<std::uint32_t>(offset));
        pieces->pieces.push_back(merged.add(piece, hashValue(piece), pieceShift, owner));
        offset = end;
    }
    section.pieces = std::move(pieces);
}

// Finds or creates output sections from several threads.
class Placement
{
public:
    explicit Placement(Link& state) : link(state) {}

    void run()
    {
        link.forEachObject([&](ObjectFile& file) { placeFile(file); });
        for (const std::unique_ptr<ObjectFile>& object : link.objects)
        {
            for (InputSection& section : object->sections)
            {
                if (!section.isAlive)
                {
                    continue;
                }
                if (section.pieces == nullptr)
                {
                    static_cast<OutputSection*>(section.output)->inputs.push_back(&section);
                }
            }
        }
        for (const auto& [key, chunk] : ordinary)
        {
            chunk->prepare();
        }
        addChunks(ordinary);
        addChunks(merged);
    }

private:
    using Key = std::tuple<std::string_view, std::uint64_t, std::uint64_t>;

    void placeFile(ObjectFile& file)
    {
        // Most sections have the same name as an earlier one.
        std::map<Key, Chunk*> known;
        std::uint32_t position = 0;
        for (InputSection& section : file.sections)
        {
            const bool isDebugInfo = !section.isLoaded() && section.name.starts_with(".debug");
            if ((link.options.strip >= StripKind::Symbols && !section.isLoaded()) ||
                (link.options.strip == StripKind::DebugInfo && isDebugInfo))
            {
                section.isAlive = false;
            }
            if (!section.isAlive)
            {
                continue;
            }
            const std::string_view name = outputName(section);
            if (canMerge(section))
            {
                const std::uint64_t flags =
                    section.flags & (elf::Loaded | elf::Mergeable | elf::Strings | elf::Executable);
                const Key key(name, flags, section.entrySize);
                Chunk*& chunk = known[key];
                if (chunk == nullptr)
                {
                    chunk = findOrCreate(merged, key, SectionType::Content, flags);
                }
                section.output = chunk;
                splitSection(section, static_cast<MergedSection&>(*chunk), position);
                continue;
            }
            const std::uint64_t flags = section.flags & (elf::Loaded | elf::PerThread);
            const Key key(name, flags, 0);
            Chunk*& chunk = known[key];
            if (chunk == nullptr)
            {
                chunk = findOrCreate(ordinary, key, section.type, flags);
            }
            section.output = chunk;
        }
        for (std::size_t index = 0; index < file.symbols.size(); ++index)
        {
            Symbol& symbol = *file.symbols[index];
            if (symbol.file != &file || symbol.index != index || symbol.section == nullptr ||
                symbol.section->pieces == nullptr || symbol.type == elf::SymbolType::Section)
            {
                continue;
            }
            std::tie(symbol.piece, symbol.value) = symbol.section->pieces->find(symbol.value);
        }
    }

    template <typename Kind>
    Kind* findOrCreate(std::map<Key, std::unique_ptr<Kind>>& chunks, const Key& key,
                       SectionType type, std::uint64_t flags)
    {
        const std::scoped_lock lock(mutex);
        std::unique_ptr<Kind>& chunk = chunks[key];
        if (chunk == nullptr)
        {
            chunk = std::make_unique<Kind>(std::string(std::get<0>(key)), type, flags);
            chunk->entrySize = std::get<2>(key);
        }
        return chunk.get();
    }

    template <typename Kind>
    void addChunks(std::map<Key, std::unique_ptr<Kind>>& chunks)
    {
        for (auto& [key, chunk] : chunks)
        {
            link.adoptChunk(std::move(chunk));
        }
    }

    Link& link;
    std::mutex mutex;
    std::map<Key, std::unique_ptr<OutputSection>> ordinary;
    std::map<Key, std::unique_ptr<MergedSection>> merged;
};

// The number after the last dot, such as 101 for `.init_array.00101`.
[[nodiscard]] std::uint32_t priorityOf(std::string_view name)
{
    const std::string_view digits = name.substr(name.rfind('.') + 1);
    std::uint32_t priority = 65536;
    std::from_chars(digits.data(), digits.data() + digits.size(), priority);
    return priority;
}

// Functions that run rarely or at the same time are close to each other.
[[nodiscard]] std::uint32_t codeOrder(std::string_view name)
{
    constexpr std::array<std::string_view, 4> groups = {".text.unlikely", ".text.exit",
                                                        ".text.startup", ".text.hot"};
    for (std::uint32_t order = 0; order < groups.size(); ++order)
    {
        if (name.starts_with(groups[order]))
        {
            return order;
        }
    }
    return static_cast<std::uint32_t>(groups.size());
}

} // namespace

void placeSections(Link& link)
{
    Placement(link).run();
    // The entries of the unwind data have their own places. Symbols can only refer to the start.
    link.unwindData = link.addChunk<UnwindData>();
    link.forEachObject([&](ObjectFile& file)
    {
        for (InputSection& section : file.sections)
        {
            section.output = section.isUnwindData ? link.unwindData : section.output;
        }
    });
}

void OutputSection::prepare()
{
    if (name == ".init_array" || name == ".fini_array" || name == ".preinit_array")
    {
        type = name == ".init_array"   ? SectionType::InitArray
               : name == ".fini_array" ? SectionType::FiniArray
                                       : SectionType::PreinitArray;
        std::ranges::stable_sort(inputs, {},
                                 [](const InputSection* input) { return priorityOf(input->name); });
    }
    else if (name == ".text")
    {
        std::ranges::stable_sort(inputs, {},
                                 [](const InputSection* input) { return codeOrder(input->name); });
    }
    bool isZero = true;
    for (const InputSection* const input : inputs)
    {
        flags |= input->flags & (elf::Writable | elf::Executable);
        alignment = std::max(alignment, input->alignment);
        isZero = isZero && input->type == SectionType::Zero;
    }
    if (isZero)
    {
        type = SectionType::Zero;
    }
    else if (type == SectionType::Zero)
    {
        type = SectionType::Content;
    }
    constexpr std::array<std::string_view, 7> protectedNames = {
        ".data.rel.ro",   ".bss.rel.ro", ".init_array", ".fini_array",
        ".preinit_array", ".jcr",        ".tdata"};
    isReadOnlyAfterStart = isLoaded() && (flags & elf::Writable) != 0 &&
                           (isThreadLocal() || std::ranges::contains(protectedNames, name));
}

void OutputSection::measure(Link& /*link*/)
{
    size = 0;
    for (InputSection* const input : inputs)
    {
        // Stops early, so that the sum cannot start again at zero.
        constexpr std::uint64_t tooLarge = std::uint64_t{1} << 62;
        if (input->size > tooLarge || size > tooLarge)
        {
            size = tooLarge;
            return;
        }
        size = alignTo(size, input->alignment);
        input->offset = size;
        size += input->size;
    }
}

void OutputSection::write(Link& link, std::span<std::uint8_t> output)
{
    constexpr std::size_t groupSize = 32;
    const bool isCode = (flags & elf::Executable) != 0;
    const bool isReached = name == ".init" || name == ".fini";
    link.inParallel((inputs.size() + groupSize - 1) / groupSize, [&](std::size_t group)
    {
        const std::size_t end = std::min(inputs.size(), (group + 1) * groupSize);
        for (std::size_t index = group * groupSize; index < end; ++index)
        {
            const InputSection& input = *inputs[index];
            const std::span<std::uint8_t> place = output.subspan(input.offset, input.size);
            if (!input.content.empty())
            {
                std::memcpy(place.data(), input.content.data(), input.content.size());
            }
            if (!input.relocations.empty())
            {
                link.machine.relocate(link,
                                      {.file = *input.file,
                                       .section = input,
                                       .relocations = input.relocations,
                                       .content = input.content,
                                       .address = address + input.offset},
                                      place);
            }
            if (isCode)
            {
                const std::uint64_t start = input.offset + input.size;
                const std::uint64_t next =
                    index + 1 < inputs.size() ? inputs[index + 1]->offset : size;
                link.machine.fillCode(output.subspan(start, next - start), isReached);
            }
        }
    });
}

MergedPiece* MergedSection::add(std::string_view content, std::uint64_t hash,
                                std::uint8_t alignmentShift, std::uint64_t owner)
{
    Part& part = parts[hash >> 59];
    const std::scoped_lock lock(part.mutex);
    const std::uint32_t known = part.index.find(hash, [&](std::uint32_t position)
    { return part.pieces[position]->content == content; });
    if (known != HashIndex::notFound)
    {
        MergedPiece* const piece = part.pieces[known];
        piece->owner = std::min(piece->owner, owner);
        piece->alignmentShift = std::max(piece->alignmentShift, alignmentShift);
        return piece;
    }
    MergedPiece* const piece = part.arena.create<MergedPiece>();
    piece->parent = this;
    piece->content = content;
    piece->owner = owner;
    piece->alignmentShift = alignmentShift;
    part.index.insert(hash, static_cast<std::uint32_t>(part.pieces.size()),
                      [&](std::uint32_t position) { return part.hashes[position]; });
    part.pieces.push_back(piece);
    part.hashes.push_back(hash);
    return piece;
}

void MergedSection::measure(Link& link)
{
    link.inParallel(parts.size(), [&](std::size_t position)
    {
        Part& part = parts[position];
        // The index is not used any more, so the order can change.
        std::ranges::sort(part.pieces, {}, &MergedPiece::owner);
        for (MergedPiece* const piece : part.pieces)
        {
            const std::uint64_t pieceAlignment = std::uint64_t{1} << piece->alignmentShift;
            part.alignment = std::max(part.alignment, pieceAlignment);
            part.size = alignTo(part.size, pieceAlignment);
            piece->offset = part.size;
            part.size += piece->content.size();
        }
    });
    for (Part& part : parts)
    {
        alignment = std::max(alignment, part.alignment);
        size = alignTo(size, part.alignment);
        part.offset = size;
        size += part.size;
    }
    link.inParallel(parts.size(), [&](std::size_t position)
    {
        for (MergedPiece* const piece : parts[position].pieces)
        {
            piece->offset += parts[position].offset;
        }
    });
}

void MergedSection::write(Link& link, std::span<std::uint8_t> output)
{
    link.inParallel(parts.size(), [&](std::size_t position)
    {
        for (const MergedPiece* const piece : parts[position].pieces)
        {
            std::memcpy(output.data() + piece->offset, piece->content.data(),
                        piece->content.size());
        }
    });
}

} // namespace blitz::link
