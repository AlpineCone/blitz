#pragma once

#include "blitz/object/object.hpp"
#include "object/byteWriter.hpp"

#include <cstdint>

// The parts of the ELF format that Blitz writes, for 64-bit little-endian machines.
namespace blitz::object::elf
{

inline constexpr std::uint64_t FileHeaderSize = 64;
inline constexpr std::uint64_t SegmentHeaderSize = 56;
inline constexpr std::uint64_t SectionHeaderSize = 64;
inline constexpr std::uint64_t SymbolSize = 24;
inline constexpr std::uint64_t RelocationSize = 24;

enum class FileType : std::uint16_t
{
    Relocatable = 1,
    Executable = 2
};

enum class SectionType : std::uint32_t
{
    None = 0,
    Content = 1,
    Symbols = 2,
    Names = 3,
    Relocations = 4,
    Zero = 8,
    Group = 17
};

enum class SegmentType : std::uint32_t
{
    Load = 1,
    Thread = 7,
    Stack = 0x6474e551
};

// Flags of sections.
inline constexpr std::uint64_t Writable = 1;
inline constexpr std::uint64_t Loaded = 2;
inline constexpr std::uint64_t Executable = 4;
inline constexpr std::uint64_t InfoIsSection = 0x40;
inline constexpr std::uint64_t InGroup = 0x200;
inline constexpr std::uint64_t ThreadLocal = 0x400;

// Flags of segments.
inline constexpr std::uint32_t MayExecute = 1;
inline constexpr std::uint32_t MayWrite = 2;
inline constexpr std::uint32_t MayRead = 4;

inline constexpr std::uint16_t AbsoluteSection = 0xfff1;

struct SectionHeader
{
    std::uint32_t name = 0;
    SectionType type = SectionType::None;
    std::uint64_t flags = 0;
    std::uint64_t address = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint32_t link = 0;
    std::uint32_t info = 0;
    std::uint64_t alignment = 1;
    std::uint64_t entrySize = 0;
};

struct SegmentHeader
{
    SegmentType type = SegmentType::Load;
    std::uint32_t flags = MayRead;
    std::uint64_t offset = 0;
    std::uint64_t address = 0;
    std::uint64_t fileSize = 0;
    std::uint64_t memorySize = 0;
    std::uint64_t alignment = 1;
};

struct FileHeader
{
    FileType type = FileType::Relocatable;
    std::uint64_t entry = 0;
    std::uint64_t segmentOffset = 0;
    std::uint16_t segmentCount = 0;
    std::uint64_t sectionOffset = 0;
    std::uint16_t sectionCount = 0;
    std::uint16_t nameSection = 0;
};

void write(ByteWriter& out, const FileHeader& header, Arch arch);
void write(ByteWriter& out, const SectionHeader& header);
void write(ByteWriter& out, const SegmentHeader& header);
void write(ByteWriter& out, const SymbolData& symbol, std::uint32_t name, std::uint16_t section,
           std::uint64_t value);

[[nodiscard]] std::uint64_t sectionFlags(SectionKind kind);

} // namespace blitz::object::elf
