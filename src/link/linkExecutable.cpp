#include "blitz/link/linkExecutable.hpp"

#include "object/elf.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace blitz::link
{
namespace
{

using namespace object;

constexpr std::uint64_t ImageBase = 0x400000;
constexpr std::uint64_t PageSize = 0x1000;

// The order of sections in the file. Neighbors with equal permissions share a segment.
enum class Region : std::uint8_t
{
    ReadOnly,
    Code,
    RelocatedReadOnly,
    ThreadData,
    ThreadZero, // Takes no addresses. Each thread gets its own copy.
    Data,
    Zero // Not in the file.
};

struct InputPlace
{
    std::size_t object;
    std::size_t section;
    std::uint64_t offset; // Inside the output section.
};

struct OutputSection
{
    std::string name;
    Region region;
    std::uint64_t alignment = 1;
    std::uint64_t size = 0;
    std::uint64_t address = 0;
    std::uint64_t fileOffset = 0;
    std::vector<InputPlace> inputs = {};

    [[nodiscard]] bool isInFile() const
    {
        return region != Region::Zero && region != Region::ThreadZero;
    }
};

struct Definition
{
    std::size_t object;
    std::size_t symbol;
    Binding binding;
};

class Linker
{
public:
    Linker(std::span<const Object> inputs, Diagnostics& messages, const LinkOptions& settings)
        : objects(inputs), diagnostics(messages), options(settings)
    {}

    std::optional<std::vector<std::uint8_t>> link()
    {
        findSymbols();
        placeSections();
        assignAddresses();
        writeContent();
        const std::optional<std::uint64_t> entry = globalAddress(options.entry);
        if (!entry)
        {
            error(std::format("no object defines `{}`, where the program starts", options.entry));
        }
        if (!entry || hasErrors)
        {
            return std::nullopt;
        }
        writeHeaders(*entry);
        return std::move(file.bytes);
    }

private:
    void error(std::string message)
    {
        hasErrors = true;
        diagnostics.error({}, std::move(message));
    }

    static Region regionOf(const SectionData& section)
    {
        const bool isZero = section.bytes.empty() && section.zeroTail != 0;
        switch (section.kind)
        {
        case SectionKind::Code:
            return Region::Code;
        case SectionKind::ReadOnly:
            return Region::ReadOnly;
        case SectionKind::RelocatedReadOnly:
            return Region::RelocatedReadOnly;
        case SectionKind::Data:
            return isZero ? Region::Zero : Region::Data;
        case SectionKind::ThreadData:
            return isZero ? Region::ThreadZero : Region::ThreadData;
        }
        return Region::Data;
    }

    static std::uint32_t permissions(Region region)
    {
        return region == Region::ReadOnly ? elf::MayRead
               : region == Region::Code   ? elf::MayRead | elf::MayExecute
                                          : elf::MayRead | elf::MayWrite;
    }

    static bool isThread(Region region)
    {
        return region == Region::ThreadData || region == Region::ThreadZero;
    }

    void findSymbols()
    {
        std::set<std::string_view> groups;
        addresses.resize(objects.size());
        for (std::size_t number = 0; number < objects.size(); ++number)
        {
            const Object& object = objects[number];
            addresses[number].resize(object.sections.size(), dropped);
            for (std::size_t index = 0; index < object.sections.size(); ++index)
            {
                const Symbol group = object.sections[index].group;
                if (!group.isValid() || groups.insert(object.symbols[group.index()].name).second)
                {
                    addresses[number][index] = 0;
                }
            }
            for (std::size_t index = 0; index < object.symbols.size(); ++index)
            {
                const SymbolData& symbol = object.symbols[index];
                if (symbol.binding == Binding::Local || !symbol.isDefined() ||
                    addresses[number][symbol.section.index()] == dropped)
                {
                    continue;
                }
                const Definition definition{number, index, symbol.binding};
                const auto [known, isNew] = definitions.try_emplace(symbol.name, definition);
                if (isNew || symbol.binding == Binding::Weak)
                {
                    continue;
                }
                if (known->second.binding == Binding::Global)
                {
                    error(std::format("`{}` is defined twice", symbol.name));
                    continue;
                }
                known->second = definition;
            }
        }
    }

    void placeSections()
    {
        for (std::size_t number = 0; number < objects.size(); ++number)
        {
            for (std::size_t index = 0; index < objects[number].sections.size(); ++index)
            {
                const SectionData& section = objects[number].sections[index];
                if (addresses[number][index] == dropped || section.size() == 0)
                {
                    continue;
                }
                const Region region = regionOf(section);
                // Sections of a group carry the name of their symbol, which no longer matters.
                std::string_view name = section.name;
                if (section.group.isValid())
                {
                    name = name.substr(0, name.find('.', 1));
                }
                auto output = std::ranges::find_if(outputs, [&](const OutputSection& other)
                { return other.region == region && other.name == name; });
                if (output == outputs.end())
                {
                    outputs.push_back({.name = std::string(name), .region = region});
                    output = outputs.end() - 1;
                }
                output->alignment = std::max(output->alignment, section.alignment);
                output->size = alignTo(output->size, section.alignment);
                output->inputs.push_back({number, index, output->size});
                output->size += section.size();
            }
        }
        std::ranges::stable_sort(outputs, {}, &OutputSection::region);
    }

    void assignAddresses()
    {
        // One segment for each set of permissions, one for thread-local data and one that keeps
        // the stack from being executable.
        std::uint64_t segmentCount = 1;
        std::uint32_t lastPermissions = elf::MayRead; // The headers are read-only data.
        bool hasThreadData = false;
        for (const OutputSection& output : outputs)
        {
            segmentCount += permissions(output.region) != lastPermissions ? 1U : 0U;
            lastPermissions = permissions(output.region);
            hasThreadData |= isThread(output.region);
        }
        segmentCount += hasThreadData ? 2U : 1U;
        std::uint64_t offset = elf::FileHeaderSize + segmentCount * elf::SegmentHeaderSize;
        std::uint64_t address = ImageBase + offset;

        segments.push_back({.offset = 0,
                            .address = ImageBase,
                            .fileSize = offset,
                            .memorySize = offset,
                            .alignment = PageSize});
        elf::SegmentHeader thread{.type = elf::SegmentType::Thread, .flags = elf::MayRead};
        std::uint64_t threadEnd = 0;
        for (OutputSection& output : outputs)
        {
            // The first thread-local section carries the alignment of all of them.
            const bool startsThread = isThread(output.region) && thread.address == 0;
            if (startsThread)
            {
                thread.alignment = threadAlignment();
                output.alignment = thread.alignment;
                threadEnd = alignTo(address, thread.alignment);
            }
            if (output.region == Region::ThreadZero)
            {
                output.address = alignTo(threadEnd, output.alignment);
                output.fileOffset = offset;
                threadEnd = output.address + output.size;
                if (startsThread)
                {
                    thread.offset = offset;
                    thread.address = output.address;
                }
                continue;
            }
            const std::uint32_t flags = permissions(output.region);
            const bool startsSegment = flags != segments.back().flags;
            if (startsSegment)
            {
                // The next page, at the same place inside it as in the file.
                address = alignTo(address, PageSize) + offset % PageSize;
            }
            // The address and the file offset stay equal modulo the page size.
            const std::uint64_t padding = alignTo(address, output.alignment) - address;
            address += padding;
            if (output.isInFile())
            {
                offset += padding;
            }
            output.address = address;
            output.fileOffset = offset;
            if (startsSegment)
            {
                segments.push_back(
                    {.flags = flags, .offset = offset, .address = address, .alignment = PageSize});
            }
            address += output.size;
            if (output.isInFile())
            {
                offset += output.size;
                segments.back().fileSize = offset - segments.back().offset;
            }
            segments.back().memorySize = address - segments.back().address;
            if (output.region == Region::ThreadData)
            {
                if (startsThread)
                {
                    thread.offset = output.fileOffset;
                    thread.address = output.address;
                }
                threadEnd = address;
                thread.fileSize = address - thread.address;
            }
        }
        if (hasThreadData)
        {
            thread.memorySize = threadEnd - thread.address;
            segments.push_back(thread);
        }
        segments.push_back({.type = elf::SegmentType::Stack,
                            .flags = elf::MayRead | elf::MayWrite,
                            .alignment = 16});
        threadSegment = thread;
        fileSize = offset;
        for (const OutputSection& output : outputs)
        {
            for (const InputPlace& input : output.inputs)
            {
                addresses[input.object][input.section] = output.address + input.offset;
            }
        }
    }

    [[nodiscard]] std::uint64_t threadAlignment() const
    {
        std::uint64_t alignment = 1;
        for (const OutputSection& output : outputs)
        {
            if (isThread(output.region))
            {
                alignment = std::max(alignment, output.alignment);
            }
        }
        return alignment;
    }

    [[nodiscard]] std::optional<std::uint64_t> globalAddress(std::string_view name) const
    {
        if (const auto known = definitions.find(name); known != definitions.end())
        {
            const Definition& definition = known->second;
            return definedAddress(definition.object, definition.symbol);
        }
        if (name == ThreadImageSymbol)
        {
            return threadSegment.address;
        }
        if (name == ThreadImageSizeSymbol)
        {
            return threadSegment.fileSize;
        }
        if (name == ThreadSizeSymbol)
        {
            return threadSegment.memorySize;
        }
        if (name == ThreadAlignmentSymbol)
        {
            return threadSegment.alignment;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::uint64_t definedAddress(std::size_t number, std::size_t index) const
    {
        const SymbolData& symbol = objects[number].symbols[index];
        return addresses[number][symbol.section.index()] + symbol.offset;
    }

    std::uint64_t symbolAddress(std::size_t number, Symbol index)
    {
        const SymbolData& symbol = objects[number].symbols[index.index()];
        if (symbol.binding == Binding::Local && symbol.isDefined())
        {
            return definedAddress(number, index.index());
        }
        if (const std::optional<std::uint64_t> address = globalAddress(symbol.name))
        {
            return *address;
        }
        if (symbol.binding != Binding::Weak && missing.insert(symbol.name).second)
        {
            error(std::format("no object defines `{}`", symbol.name));
        }
        return 0;
    }

    void writeContent()
    {
        file.bytes.resize(fileSize);
        for (const OutputSection& output : outputs)
        {
            if (!output.isInFile())
            {
                continue;
            }
            for (const InputPlace& input : output.inputs)
            {
                const SectionData& section = objects[input.object].sections[input.section];
                const std::uint64_t start = output.fileOffset + input.offset;
                std::ranges::copy(section.bytes,
                                  file.bytes.begin() + static_cast<std::ptrdiff_t>(start));
                for (const Relocation& relocation : section.relocations)
                {
                    relocate(input, relocation, start + relocation.offset,
                             output.address + input.offset + relocation.offset);
                }
            }
        }
    }

    void writeNumber(std::uint64_t offset, std::uint64_t value, unsigned size)
    {
        for (unsigned index = 0; index < size; ++index)
        {
            file.bytes[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void relocate(const InputPlace& input, const Relocation& relocation, std::uint64_t offset,
                  std::uint64_t place)
    {
        const std::uint64_t target = symbolAddress(input.object, relocation.symbol) +
                                     static_cast<std::uint64_t>(relocation.addend);
        std::uint64_t value = target - place;
        switch (relocation.kind)
        {
        case RelocationKind::Absolute64:
            writeNumber(offset, target, 8);
            return;
        case RelocationKind::X86TableLoad32:
            // The address is known, so the load from a table becomes a calculation: `mov`
            // turns into `lea`.
            file.bytes[offset - 2] = 0x8d;
            break;
        case RelocationKind::X86ThreadOffset32:
            // The variables of a thread end where its thread pointer points.
            value = target - threadSegment.address -
                    alignTo(threadSegment.memorySize, threadSegment.alignment);
            break;
        case RelocationKind::Relative32:
        case RelocationKind::X86Call32:
            break;
        }
        const auto number = static_cast<std::int64_t>(value);
        if (number != static_cast<std::int32_t>(number))
        {
            const std::string& name = objects[input.object].symbols[relocation.symbol.index()].name;
            error(std::format("`{}` is too far away from where it is used", name));
        }
        writeNumber(offset, value, 4);
    }

    void writeHeaders(std::uint64_t entry)
    {
        elf::FileHeader header{.type = elf::FileType::Executable,
                               .entry = entry,
                               .segmentOffset = elf::FileHeaderSize,
                               .segmentCount = static_cast<std::uint16_t>(segments.size())};
        if (!options.strip)
        {
            writeSectionTable(header);
        }
        ByteWriter start;
        elf::write(start, header, objects.front().target.arch);
        for (const elf::SegmentHeader& segment : segments)
        {
            elf::write(start, segment);
        }
        std::ranges::copy(start.bytes, file.bytes.begin());
    }

    // Describes the sections and symbols for debuggers and other tools.
    void writeSectionTable(elf::FileHeader& header)
    {
        NameTable names;
        std::vector<elf::SectionHeader> headers(1);
        for (const OutputSection& output : outputs)
        {
            const bool isThreadLocal = isThread(output.region);
            const std::uint32_t flags = permissions(output.region);
            headers.push_back(
                {.name = names.add(output.name),
                 .type = output.isInFile() ? elf::SectionType::Content : elf::SectionType::Zero,
                 .flags = elf::Loaded | ((flags & elf::MayWrite) != 0 ? elf::Writable : 0) |
                          ((flags & elf::MayExecute) != 0 ? elf::Executable : 0) |
                          (isThreadLocal ? elf::ThreadLocal : 0),
                 .address = output.address,
                 .offset = output.fileOffset,
                 .size = output.size,
                 .alignment = output.alignment});
        }
        ByteWriter symbols;
        NameTable symbolNames;
        symbols.writeZeros(elf::SymbolSize);
        std::uint32_t localCount = 1;
        for (const bool wantsLocal : {true, false})
        {
            for (std::size_t number = 0; number < objects.size(); ++number)
            {
                for (std::size_t index = 0; index < objects[number].symbols.size(); ++index)
                {
                    writeSymbol(symbols, symbolNames, number, index, wantsLocal);
                }
            }
            if (wantsLocal)
            {
                localCount = static_cast<std::uint32_t>(symbols.size() / elf::SymbolSize);
            }
        }
        const auto addTable = [&](elf::SectionHeader table, std::string_view name,
                                  std::span<const std::uint8_t> content)
        {
            file.align(8);
            table.name = names.add(name);
            table.offset = file.size();
            table.size = content.size();
            file.write(content);
            headers.push_back(table);
        };
        addTable({.type = elf::SectionType::Symbols,
                  .link = static_cast<std::uint32_t>(headers.size() + 1),
                  .info = localCount,
                  .alignment = 8,
                  .entrySize = elf::SymbolSize},
                 ".symtab", symbols.bytes);
        addTable({.type = elf::SectionType::Names}, ".strtab", symbolNames.bytes);
        const std::uint32_t namesName = names.add(".shstrtab");
        addTable({.type = elf::SectionType::Names}, "", names.bytes);
        headers.back().name = namesName;
        file.align(8);
        header.sectionOffset = file.size();
        header.sectionCount = static_cast<std::uint16_t>(headers.size());
        header.nameSection = static_cast<std::uint16_t>(headers.size() - 1);
        for (const elf::SectionHeader& section : headers)
        {
            elf::write(file, section);
        }
    }

    void writeSymbol(ByteWriter& symbols, NameTable& names, std::size_t number, std::size_t index,
                     bool wantsLocal)
    {
        SymbolData symbol = objects[number].symbols[index];
        const bool isLocal = symbol.binding == Binding::Local;
        if (!symbol.isDefined() || isLocal != wantsLocal ||
            addresses[number][symbol.section.index()] == dropped)
        {
            return;
        }
        if (!isLocal)
        {
            const Definition& chosen = definitions.at(symbol.name);
            if (chosen.object != number || chosen.symbol != index)
            {
                return;
            }
        }
        std::uint64_t value = definedAddress(number, index);
        std::uint16_t section = elf::AbsoluteSection;
        for (std::size_t output = 0; output < outputs.size(); ++output)
        {
            const OutputSection& candidate = outputs[output];
            if (value >= candidate.address && value <= candidate.address + candidate.size &&
                isThread(candidate.region) == (symbol.kind == SymbolKind::ThreadLocal))
            {
                section = static_cast<std::uint16_t>(output + 1);
            }
        }
        if (symbol.kind == SymbolKind::ThreadLocal)
        {
            value -= threadSegment.address;
        }
        elf::write(symbols, symbol, names.add(symbol.name), section, value);
    }

    static constexpr std::uint64_t dropped = std::numeric_limits<std::uint64_t>::max();

    std::span<const Object> objects;
    Diagnostics& diagnostics;
    const LinkOptions& options;
    std::unordered_map<std::string_view, Definition> definitions;
    std::vector<std::vector<std::uint64_t>> addresses; // Of every section of every object.
    std::vector<OutputSection> outputs;
    std::vector<elf::SegmentHeader> segments;
    elf::SegmentHeader threadSegment;
    std::uint64_t fileSize = 0;
    std::set<std::string_view> missing;
    ByteWriter file;
    bool hasErrors = false;
};

} // namespace

std::optional<std::vector<std::uint8_t>> linkExecutable(std::span<const Object> objects,
                                                        Diagnostics& diagnostics,
                                                        const LinkOptions& options)
{
    check(!objects.empty(), "linking needs at least one object");
    return Linker(objects, diagnostics, options).link();
}

} // namespace blitz::link
