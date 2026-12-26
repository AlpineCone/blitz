#include "link/state.hpp"

#include <algorithm>
#include <array>
#include <string_view>

// The symbols that the linker defines itself, mostly for the C library.
namespace blitz::link
{
namespace
{

using Address = std::uint64_t (*)(const Link& link);

struct Provided
{
    std::string_view name;
    Address address;
};

[[nodiscard]] std::uint64_t startOf(const Link& link, std::string_view chunk)
{
    const Chunk* const found = link.findChunk(chunk);
    return found != nullptr ? found->address : 0;
}

[[nodiscard]] std::uint64_t endOf(const Link& link, std::string_view chunk)
{
    const Chunk* const found = link.findChunk(chunk);
    return found != nullptr ? found->address + found->size : 0;
}

[[nodiscard]] std::uint64_t imageStart(const Link& link)
{
    return link.canMove() ? 0 : link.options.imageBase;
}

// The end of the last chunk that fits, or of the headers.
template <typename Fits>
[[nodiscard]] std::uint64_t endOfLast(const Link& link, const Fits& fits)
{
    std::uint64_t end = imageStart(link);
    for (const Chunk* const chunk : link.chunks)
    {
        if (chunk->isLoaded() && !(chunk->isThreadLocal() && !chunk->isInFile()) && fits(*chunk))
        {
            end = std::max(end, chunk->address + chunk->size);
        }
    }
    return end;
}

[[nodiscard]] std::uint64_t endOfImage(const Link& link)
{
    return endOfLast(link, [](const Chunk&) { return true; });
}

[[nodiscard]] std::uint64_t endOfCode(const Link& link)
{
    return endOfLast(link, [](const Chunk& chunk) { return (chunk.flags & elf::Executable) != 0; });
}

[[nodiscard]] std::uint64_t endOfData(const Link& link)
{
    return endOfLast(link, [](const Chunk& chunk) { return chunk.isInFile(); });
}

// The functions that choose other functions. A static program has to call them itself.
[[nodiscard]] std::uint64_t indirectStart(const Link& link)
{
    const DynamicRelocations& all = *link.dynamicRelocations;
    return link.needsDynamicSection() ? 0
                                      : all.address + all.size - all.indirectCount * all.entrySize;
}

[[nodiscard]] std::uint64_t indirectEnd(const Link& link)
{
    const DynamicRelocations& all = *link.dynamicRelocations;
    return link.needsDynamicSection() ? 0 : all.address + all.size;
}

constexpr auto AllProvided = std::to_array<Provided>({
    {"__ehdr_start", imageStart},
    {"__executable_start", imageStart},
    {"__dso_handle", imageStart},
    {"_etext", endOfCode},
    {"etext", endOfCode},
    {"__etext", endOfCode},
    {"_edata", endOfData},
    {"edata", endOfData},
    {"_end", endOfImage},
    {"end", endOfImage},
    {"__bss_start", [](const Link& link)
{ return link.findChunk(".bss") != nullptr ? startOf(link, ".bss") : endOfData(link); }},
    {"__preinit_array_start", [](const Link& link) { return startOf(link, ".preinit_array"); }},
    {"__preinit_array_end", [](const Link& link) { return endOf(link, ".preinit_array"); }},
    {"__init_array_start", [](const Link& link) { return startOf(link, ".init_array"); }},
    {"__init_array_end", [](const Link& link) { return endOf(link, ".init_array"); }},
    {"__fini_array_start", [](const Link& link) { return startOf(link, ".fini_array"); }},
    {"__fini_array_end", [](const Link& link) { return endOf(link, ".fini_array"); }},
    {"__rela_iplt_start", indirectStart},
    {"__rela_iplt_end", indirectEnd},
    {"__GNU_EH_FRAME_HDR", [](const Link& link) { return startOf(link, ".eh_frame_hdr"); }},
    {"_GLOBAL_OFFSET_TABLE_", [](const Link& link) { return link.addresses->address; }},
    {"_DYNAMIC", [](const Link& link) { return startOf(link, ".dynamic"); }},
    // The place from which `x@dtpoff` counts. In programs that is the thread pointer.
    {"_TLS_MODULE_BASE_",
     [](const Link& link)
{
    const std::uint64_t start = link.threadSegment.address;
    return link.isShared() ? start : start - link.machine.threadOffset(link, start);
}},
    {ThreadImageSymbol, [](const Link& link) { return std::uint64_t{link.threadSegment.address}; }},
    {ThreadImageSizeSymbol,
     [](const Link& link) { return std::uint64_t{link.threadSegment.fileSize}; }},
    {ThreadSizeSymbol,
     [](const Link& link) { return std::uint64_t{link.threadSegment.memorySize}; }},
    {ThreadAlignmentSymbol,
     [](const Link& link) { return std::uint64_t{link.threadSegment.alignment}; }},
});

constexpr std::string_view StartPrefix = "__start_";
constexpr std::string_view StopPrefix = "__stop_";

void provide(Symbol& symbol)
{
    symbol.file = nullptr;
    symbol.isLinkerDefined = true;
    symbol.isImported = false;
    symbol.isExported = false;
    symbol.isWeak = false;
    symbol.visibility = elf::Visibility::Hidden;
    symbol.type = elf::SymbolType::None;
}

} // namespace

void defineLinkerSymbols(Link& link)
{
    for (const Provided& provided : AllProvided)
    {
        Symbol* const symbol = link.symbols.find(provided.name);
        const bool isDefined =
            symbol != nullptr && symbol->file != nullptr && !symbol->file->isShared;
        // The C library checks whether this one exists.
        const bool isWanted = provided.name != "_DYNAMIC" || link.needsDynamicSection();
        if (symbol != nullptr && !isDefined && isWanted)
        {
            provide(*symbol);
        }
    }
    link.symbols.forEach([&](Symbol& symbol)
    {
        const std::string_view section =
            symbol.name.starts_with(StartPrefix)  ? symbol.name.substr(StartPrefix.size())
            : symbol.name.starts_with(StopPrefix) ? symbol.name.substr(StopPrefix.size())
                                                  : std::string_view();
        if (symbol.file == nullptr && !section.empty() && link.findChunk(section) != nullptr)
        {
            provide(symbol);
        }
    });
}

void assignLinkerSymbols(Link& link)
{
    for (const Provided& provided : AllProvided)
    {
        Symbol* const symbol = link.symbols.find(provided.name);
        if (symbol != nullptr && symbol->isLinkerDefined)
        {
            symbol->value = provided.address(link);
        }
    }
    link.symbols.forEach([&](Symbol& symbol)
    {
        if (symbol.isLinkerDefined && symbol.name.starts_with(StartPrefix))
        {
            symbol.value = startOf(link, symbol.name.substr(StartPrefix.size()));
        }
        else if (symbol.isLinkerDefined && symbol.name.starts_with(StopPrefix))
        {
            symbol.value = endOf(link, symbol.name.substr(StopPrefix.size()));
        }
    });
}

} // namespace blitz::link
