#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace blitz
{

// The content of a file, without copying it where the system allows that.
class MappedFile
{
public:
    // Returns nothing if the file cannot be read.
    [[nodiscard]] static std::optional<MappedFile> open(const std::string& path);

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile();

    [[nodiscard]] std::span<const std::uint8_t> bytes() const { return content; }

private:
    MappedFile() = default;

    std::span<const std::uint8_t> content;
    std::vector<std::uint8_t> copy; // Holds the content if it is not mapped.
};

// A new file whose content is written in memory. Only a finished one replaces an older file.
class MappedOutput
{
public:
    // Returns nothing if the file cannot be created. The content starts with zeros.
    [[nodiscard]] static std::optional<MappedOutput> create(const std::string& path,
                                                            std::uint64_t size);

    MappedOutput(MappedOutput&& other) noexcept;
    MappedOutput& operator=(MappedOutput&& other) noexcept;
    MappedOutput(const MappedOutput&) = delete;
    MappedOutput& operator=(const MappedOutput&) = delete;
    // Removes a file that was not finished.
    ~MappedOutput();

    [[nodiscard]] std::span<std::uint8_t> bytes() { return content; }

    // Puts the file at its place. False if that fails.
    [[nodiscard]] bool finish(bool isProgram);

private:
    MappedOutput() = default;

    void release();

    std::span<std::uint8_t> content;
    std::vector<std::uint8_t> copy; // Holds the content if it is not mapped.
    std::string path;
    std::string temporaryPath; // Empty if there is no such file.
};

} // namespace blitz
