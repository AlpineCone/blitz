#include "link/memoryImage.hpp"

#include "blitz/target/dataLayout.hpp"
#include "link/relocation.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <span>

namespace blitz::link
{
namespace
{

using namespace object;

constexpr std::uint64_t AddressSize = 8;
constexpr std::uint64_t JumpSize = 8;
constexpr std::uint64_t CodeMargin = 16;

// The parts of an image, in this order. Each one starts at a new page.
enum class Part : std::uint8_t
{
    Code,
    ReadOnly,
    Data
};

constexpr std::size_t PartCount = 3;

[[nodiscard]] Part partOf(const SectionData& section)
{
    switch (section.kind)
    {
    case SectionKind::Code:
        return Part::Code;
    case SectionKind::ReadOnly:
    case SectionKind::RelocatedReadOnly:
        return Part::ReadOnly;
    default:
        return Part::Data;
    }
}

class Loader
{
public:
    Loader(const Object& input, FindSymbol find, Diagnostics& messages)
        : object(input), findSymbol(find), diagnostics(messages),
          sectionOffsets(input.sections.size()), addresses(input.symbols.size()),
          tableIndices(input.symbols.size())
    {}

    std::optional<MemoryImage> load()
    {
        placeSections();
        if (hasErrors)
        {
            return std::nullopt;
        }
        auto memory = std::make_unique<ExecutableMemory>(imageSize);
        if (memory->bytes().empty())
        {
            error("there is not enough memory for the program");
            return std::nullopt;
        }
        bytes = memory->bytes();
        base = reinterpret_cast<std::uintptr_t>(bytes.data());
        findAddresses();
        writeTable();
        writeSections();
        for (const Part part : {Part::Code, Part::ReadOnly})
        {
            const PartPlace& place = parts[static_cast<std::size_t>(part)];
            if (place.size != 0 &&
                !memory->protect(place.offset, place.size,
                                 part == Part::Code ? MemoryAccess::Execute : MemoryAccess::Read))
            {
                error("the system does not allow running code from memory");
            }
        }
        if (hasErrors)
        {
            return std::nullopt;
        }
        MemoryImage image = {.memory = std::move(memory), .symbols = {}};
        for (std::size_t index = 0; index < object.symbols.size(); ++index)
        {
            const SymbolData& symbol = object.symbols[index];
            if (symbol.isDefined() && symbol.binding != Binding::Local)
            {
                image.symbols.emplace_back(symbol.name, addresses[index]);
            }
        }
        return image;
    }

private:
    struct PartPlace
    {
        std::uint64_t offset = 0;
        std::uint64_t size = 0; // Full pages.
    };

    void error(std::string message)
    {
        hasErrors = true;
        diagnostics.error({}, std::move(message));
    }

    // The addresses of symbols from elsewhere go into a table, because they may be out of reach.
    // For calls, there are also jumps that go through this table.
    void placeSections()
    {
        std::uint64_t tableSize = 0;
        for (std::size_t index = 0; index < object.symbols.size(); ++index)
        {
            if (!object.symbols[index].isDefined())
            {
                tableIndices[index] = tableSize++;
            }
        }
        std::uint64_t offset = 0;
        for (std::size_t part = 0; part < PartCount; ++part)
        {
            const std::uint64_t start = offset;
            if (part == static_cast<std::size_t>(Part::Code))
            {
                // Programs built with Clang's checks for function pointers read the bytes in front
                // of a function, so something has to be there.
                offset += CodeMargin;
                jumpOffset = offset;
                offset += tableSize * JumpSize;
            }
            if (part == static_cast<std::size_t>(Part::ReadOnly))
            {
                tableOffset = offset;
                offset += tableSize * AddressSize;
            }
            for (std::size_t index = 0; index < object.sections.size(); ++index)
            {
                const SectionData& section = object.sections[index];
                if (static_cast<std::size_t>(partOf(section)) != part)
                {
                    continue;
                }
                if (section.kind == SectionKind::ThreadData)
                {
                    error("thread-local variables do not work in memory yet");
                    return;
                }
                if (section.alignment > ExecutableMemory::pageSize())
                {
                    error("the alignment of a variable is too large");
                    return;
                }
                offset = alignTo(offset, section.alignment);
                sectionOffsets[index] = offset;
                offset += section.size();
            }
            offset = alignTo(offset, ExecutableMemory::pageSize());
            parts[part] = {.offset = start, .size = offset - start};
        }
        imageSize = std::max<std::uint64_t>(offset, 1);
    }

    void findAddresses()
    {
        for (std::size_t index = 0; index < object.symbols.size(); ++index)
        {
            const SymbolData& symbol = object.symbols[index];
            if (symbol.isDefined())
            {
                addresses[index] = base + sectionOffsets[symbol.section.index()] + symbol.offset;
                continue;
            }
            const std::optional<std::uint64_t> found = findSymbol(symbol.name);
            if (!found && symbol.binding != Binding::Weak && isUsed(Symbol(index)))
            {
                error(std::format("nothing defines `{}`", symbol.name));
            }
            addresses[index] = found.value_or(0);
        }
    }

    [[nodiscard]] bool isUsed(Symbol symbol) const
    {
        return std::ranges::any_of(object.sections, [&](const SectionData& section)
        {
            return std::ranges::any_of(section.relocations, [&](const Relocation& relocation)
            { return relocation.symbol == symbol; });
        });
    }

    [[nodiscard]] std::uint64_t tableEntry(std::size_t symbol) const
    {
        return tableOffset + tableIndices[symbol] * AddressSize;
    }

    [[nodiscard]] std::uint64_t jumpEntry(std::size_t symbol) const
    {
        return jumpOffset + tableIndices[symbol] * JumpSize;
    }

    void writeNumber(std::uint64_t offset, std::uint64_t value, std::size_t size)
    {
        for (std::size_t index = 0; index < size; ++index)
        {
            bytes[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void writeTable()
    {
        for (std::size_t index = 0; index < object.symbols.size(); ++index)
        {
            if (object.symbols[index].isDefined())
            {
                continue;
            }
            writeNumber(tableEntry(index), addresses[index], AddressSize);
            // jmp [rip + distance]
            const std::uint64_t jump = jumpEntry(index);
            bytes[jump] = 0xff;
            bytes[jump + 1] = 0x25;
            writeNumber(jump + 2, tableEntry(index) - (jump + 6), 4);
        }
    }

    void writeSections()
    {
        for (std::size_t index = 0; index < object.sections.size(); ++index)
        {
            const SectionData& section = object.sections[index];
            const std::uint64_t start = sectionOffsets[index];
            const std::span<std::uint8_t> target = bytes.subspan(start, section.size());
            std::ranges::copy(section.bytes, target.begin());
            for (const Relocation& relocation : section.relocations)
            {
                writeRelocation(target, relocation, base + start + relocation.offset);
            }
        }
    }

    void writeRelocation(std::span<std::uint8_t> section, const Relocation& relocation,
                         std::uint64_t place)
    {
        const std::size_t index = relocation.symbol.index();
        const SymbolData& symbol = object.symbols[index];
        const RelocationAddresses known = {.symbol = addresses[index], .place = place};
        if (isInReach(relocation, known))
        {
            relocate(section, relocation, known);
            return;
        }
        if (symbol.isDefined() || (relocation.kind != RelocationKind::X86Call32 &&
                                   relocation.kind != RelocationKind::X86TableLoad32))
        {
            error(std::format("`{}` is too far away from where it is used", symbol.name));
            return;
        }
        const bool isCall = relocation.kind == RelocationKind::X86Call32;
        // The instruction stays a load from the table.
        Relocation indirect = relocation;
        indirect.kind = RelocationKind::Relative32;
        relocate(
            section, indirect,
            {.symbol = base + (isCall ? jumpEntry(index) : tableEntry(index)), .place = place});
    }

    const Object& object;
    FindSymbol findSymbol;
    Diagnostics& diagnostics;
    std::vector<std::uint64_t> sectionOffsets;
    std::vector<std::uint64_t> addresses;    // Of all symbols.
    std::vector<std::uint64_t> tableIndices; // Of the symbols from elsewhere.
    std::array<PartPlace, PartCount> parts;
    std::uint64_t jumpOffset = 0;
    std::uint64_t tableOffset = 0;
    std::uint64_t imageSize = 0;
    std::uint64_t base = 0;
    std::span<std::uint8_t> bytes;
    bool hasErrors = false;
};

} // namespace

std::optional<MemoryImage> loadIntoMemory(const Object& object, FindSymbol findSymbol,
                                          Diagnostics& diagnostics)
{
    return Loader(object, findSymbol, diagnostics).load();
}

} // namespace blitz::link
