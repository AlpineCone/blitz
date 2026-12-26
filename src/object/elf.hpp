#pragma once

#include "base/littleEndian.hpp"
#include "blitz/object/object.hpp"

#include <array>
#include <cstdint>
#include <type_traits>
#include <utility>

// The ELF format for 64-bit little-endian machines. The structures have the layout of the file.
namespace blitz::object::elf
{

inline constexpr std::array<std::uint8_t, 7> Identification = {0x7f, 'E', 'L', 'F', 2, 1, 1};

enum class FileType : std::uint16_t // NOLINT(performance-enum-size): the size is in the file.
{
    Relocatable = 1,
    Executable = 2,
    Shared = 3 // Also programs that can run at any address.
};

enum class Machine : std::uint16_t // NOLINT(performance-enum-size): the size is in the file.
{
    None = 0,
    X86_64 = 62,
    AArch64 = 183,
    RiscV = 243
};

struct FileHeader
{
    std::array<std::uint8_t, 16> identification = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    Little<FileType> type = FileType::Relocatable;
    Little<Machine> machine = Machine::None;
    Little32 version = 1;
    Little64 entry = {};
    Little64 segmentOffset = {};
    Little64 sectionOffset = {};
    Little32 flags = {};
    Little16 headerSize = std::uint16_t{64};
    Little16 segmentHeaderSize = std::uint16_t{56};
    Little16 segmentCount = {};
    Little16 sectionHeaderSize = std::uint16_t{64};
    Little16 sectionCount = {}; // Zero if there are too many. Then the first section has the count.
    Little16 nameSection = {};  // `ExtendedSection` if the number is in the first section.
};

enum class SectionType : std::uint32_t
{
    None = 0,
    Content = 1,
    Symbols = 2,
    Names = 3,
    Relocations = 4,
    Hash = 5,
    Dynamic = 6,
    Note = 7,
    Zero = 8,
    ShortRelocations = 9, // The addends are in the content.
    DynamicSymbols = 11,
    InitArray = 14,
    FiniArray = 15,
    PreinitArray = 16,
    Group = 17,
    ExtendedSections = 18, // The section numbers that did not fit into the symbols.
    AddressSignificance = 0x6fff4c03,
    GnuHash = 0x6ffffff6,
    VersionDefinitions = 0x6ffffffd,
    VersionNeeds = 0x6ffffffe,
    VersionNumbers = 0x6fffffff,
    X86Unwind = 0x70000001
};

// Flags of sections.
inline constexpr std::uint64_t Writable = 1;
inline constexpr std::uint64_t Loaded = 2;
inline constexpr std::uint64_t Executable = 4;
inline constexpr std::uint64_t Mergeable = 0x10;
inline constexpr std::uint64_t Strings = 0x20;
inline constexpr std::uint64_t InfoIsSection = 0x40;
inline constexpr std::uint64_t LinkOrder = 0x80;
inline constexpr std::uint64_t InGroup = 0x200;
inline constexpr std::uint64_t PerThread = 0x400;
inline constexpr std::uint64_t Compressed = 0x800;
inline constexpr std::uint64_t Retained = 0x200000;
inline constexpr std::uint64_t Excluded = 0x80000000;

struct SectionHeader
{
    Little32 name = {};
    Little<SectionType> type = SectionType::None;
    Little64 flags = {};
    Little64 address = {};
    Little64 offset = {};
    Little64 size = {};
    Little32 link = {};
    Little32 info = {};
    Little64 alignment = std::uint64_t{1};
    Little64 entrySize = {};
};

enum class SegmentType : std::uint32_t
{
    Load = 1,
    Dynamic = 2,
    Interpreter = 3,
    Note = 4,
    Headers = 6,
    Thread = 7,
    UnwindTable = 0x6474e550,
    Stack = 0x6474e551,
    ReadOnlyAfterStart = 0x6474e552
};

// Flags of segments.
inline constexpr std::uint32_t MayExecute = 1;
inline constexpr std::uint32_t MayWrite = 2;
inline constexpr std::uint32_t MayRead = 4;

struct SegmentHeader
{
    Little<SegmentType> type = SegmentType::Load;
    Little32 flags = MayRead;
    Little64 offset = {};
    Little64 address = {};
    Little64 physicalAddress = {};
    Little64 fileSize = {};
    Little64 memorySize = {};
    Little64 alignment = std::uint64_t{1};
};

// Section numbers of symbols with a special meaning.
inline constexpr std::uint16_t UndefinedSection = 0;
inline constexpr std::uint16_t FirstReservedSection = 0xff00;
inline constexpr std::uint16_t AbsoluteSection = 0xfff1;
inline constexpr std::uint16_t CommonSection = 0xfff2;
inline constexpr std::uint16_t ExtendedSection = 0xffff;

enum class SymbolBinding : std::uint8_t
{
    Local = 0,
    Global = 1,
    Weak = 2,
    Unique = 10 // Global, and only one per process.
};

enum class SymbolType : std::uint8_t
{
    None = 0,
    Data = 1,
    Function = 2,
    Section = 3,
    File = 4,
    Common = 5,
    ThreadLocal = 6,
    IndirectFunction = 10 // Returns the address of the function to use.
};

enum class Visibility : std::uint8_t
{
    Default = 0,
    Internal = 1,
    Hidden = 2,
    Protected = 3
};

struct SymbolEntry
{
    Little32 name = {};
    std::uint8_t info = 0;
    std::uint8_t other = 0;
    Little16 section = {};
    Little64 value = {};
    Little64 size = {};

    [[nodiscard]] SymbolBinding binding() const { return static_cast<SymbolBinding>(info >> 4); }

    [[nodiscard]] SymbolType type() const { return static_cast<SymbolType>(info & 15); }

    [[nodiscard]] Visibility visibility() const { return static_cast<Visibility>(other & 3); }

    void setInfo(SymbolBinding binding, SymbolType type)
    {
        info =
            static_cast<std::uint8_t>(std::to_underlying(binding) << 4 | std::to_underlying(type));
    }
};

struct RelocationEntry
{
    Little64 offset = {};
    Little32 type = {};
    Little32 symbol = {};
    Little<std::int64_t> addend = {};
};

struct NoteHeader
{
    Little32 nameSize = {};
    Little32 contentSize = {};
    Little32 type = {};
};

enum class DynamicTag : std::int64_t // NOLINT(performance-enum-size): the size is in the file.
{
    End = 0,
    Needed = 1,
    Names = 5,
    Symbols = 6,
    Relocations = 7,
    RelocationsSize = 8,
    RelocationSize = 9, // Of each one.
    NamesSize = 10,
    SymbolSize = 11,
    Start = 12,
    Finish = 13,
    LibraryName = 14,
    Debug = 21,
    InitArray = 25,
    FiniArray = 26,
    InitArraySize = 27,
    FiniArraySize = 28,
    SearchPaths = 29,
    Flags = 30,
    PreinitArray = 32,
    PreinitArraySize = 33,
    GnuHash = 0x6ffffef5,
    VersionNumbers = 0x6ffffff0,
    RelativeCount = 0x6ffffff9,
    MoreFlags = 0x6ffffffb,
    VersionDefinitions = 0x6ffffffc,
    VersionDefinitionCount = 0x6ffffffd,
    VersionNeeds = 0x6ffffffe,
    VersionNeedCount = 0x6fffffff
};

struct DynamicEntry
{
    Little<DynamicTag> tag = DynamicTag::End;
    Little64 value = {};
};

// The versions of the symbols that a shared library defines.
struct VersionDefinition
{
    Little16 revision = std::uint16_t{1};
    Little16 flags = {}; // 1 for the entry with the name of the library.
    Little16 number = {};
    Little16 nameCount = {};
    Little32 hash = {};
    Little32 names = {}; // The distance to the first `VersionName`.
    Little32 next = {};
};

struct VersionName
{
    Little32 name = {};
    Little32 next = {};
};

// The versions that a file needs from a shared library.
struct VersionNeed
{
    Little16 revision = std::uint16_t{1};
    Little16 count = {};
    Little32 file = {};
    Little32 versions = {}; // The distance to the first `NeededVersion`.
    Little32 next = {};
};

struct NeededVersion
{
    Little32 hash = {};
    Little16 flags = {};
    Little16 number = {};
    Little32 name = {};
    Little32 next = {};
};

inline constexpr std::uint16_t LocalVersion = 0;
inline constexpr std::uint16_t GlobalVersion = 1;
inline constexpr std::uint16_t HiddenVersion = 0x8000; // Only used when asked for by name.

static_assert(sizeof(FileHeader) == 64 && std::is_trivially_copyable_v<FileHeader>);
static_assert(sizeof(SectionHeader) == 64);
static_assert(sizeof(SegmentHeader) == 56);
static_assert(sizeof(SymbolEntry) == 24);
static_assert(sizeof(RelocationEntry) == 24);
static_assert(alignof(SymbolEntry) == 1);

[[nodiscard]] Machine machineOf(Arch arch);
[[nodiscard]] std::uint32_t relocationType(RelocationKind kind);

} // namespace blitz::object::elf
