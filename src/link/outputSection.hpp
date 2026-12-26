#pragma once

#include "link/inputFile.hpp"

#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

class Link;

// A part of the output with its own section header.
class Chunk
{
public:
    Chunk(std::string sectionName, elf::SectionType sectionType, std::uint64_t sectionFlags,
          std::uint64_t sectionAlignment = 1)
        : name(std::move(sectionName)), type(sectionType), flags(sectionFlags),
          alignment(sectionAlignment)
    {}

    Chunk(const Chunk&) = delete;
    Chunk& operator=(const Chunk&) = delete;
    virtual ~Chunk() = default;

    // Works out the size. Called before anything has an address.
    virtual void measure(Link& /*link*/) {}

    // Writes the content once all addresses are known. The bytes are zero before.
    virtual void write(Link& /*link*/, std::span<std::uint8_t> /*output*/) {}

    [[nodiscard]] bool isLoaded() const { return (flags & elf::Loaded) != 0; }

    [[nodiscard]] bool isThreadLocal() const { return (flags & elf::PerThread) != 0; }

    [[nodiscard]] bool isInFile() const { return type != elf::SectionType::Zero; }

    // The permissions that the content needs while the program runs.
    [[nodiscard]] std::uint32_t permissions() const
    {
        return elf::MayRead | ((flags & elf::Writable) != 0 ? elf::MayWrite : 0) |
               ((flags & elf::Executable) != 0 ? elf::MayExecute : 0);
    }

    std::string name;
    elf::SectionType type;
    std::uint64_t flags;
    std::uint64_t alignment;
    std::uint64_t size = 0;
    std::uint64_t address = 0;
    std::uint64_t fileOffset = 0;
    std::uint64_t entrySize = 0;
    const Chunk* linkedTo = nullptr; // The section that the header names.
    std::uint32_t info = 0;
    std::uint32_t number = 0;          // Of its header. Zero without one.
    bool isReadOnlyAfterStart = false; // The loader fills it and then protects it.
};

// Input sections with the same name and purpose, one after the other.
class OutputSection final : public Chunk
{
public:
    using Chunk::Chunk;

    // Sorts the inputs, and takes the flags and the alignment from them.
    void prepare();
    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

    std::vector<InputSection*> inputs;
};

// Strings or constants from many files, each one only once.
class MergedSection final : public Chunk
{
public:
    using Chunk::Chunk;

    MergedPiece* add(std::string_view content, std::uint64_t hash, std::uint8_t alignmentShift,
                     std::uint64_t owner);

    void measure(Link& link) override;
    void write(Link& link, std::span<std::uint8_t> output) override;

private:
    struct alignas(64) Part
    {
        std::mutex mutex;
        HashIndex index;
        std::vector<MergedPiece*> pieces;
        std::vector<std::uint64_t> hashes;
        Arena arena;
        std::uint64_t alignment = 1;
        std::uint64_t size = 0;
        std::uint64_t offset = 0;
    };

    std::array<Part, 32> parts;
};

} // namespace blitz::link
