#pragma once

#include "blitz/base/handle.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace blitz
{

// Describes why an operation failed, in words meant for the person using the program.
struct Error
{
    std::string message;
};

template <typename T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> failure(std::string message)
{
    return std::unexpected(Error{std::move(message)});
}

using SourceFile = Handle<struct SourceFileTag>;

// A position in a source file, counted in bytes. Lines and columns are worked out on demand.
struct SourceLocation
{
    SourceFile file;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;

    [[nodiscard]] bool isValid() const { return file.isValid(); }

    friend bool operator==(const SourceLocation&, const SourceLocation&) = default;
};

struct LineColumn
{
    std::uint32_t line;   // Starts at 1.
    std::uint32_t column; // Starts at 1 and counts bytes.
};

class SourceManager
{
public:
    SourceFile addFile(std::string name, std::string text);

    [[nodiscard]] std::string_view name(SourceFile file) const { return files[file.index()].name; }

    [[nodiscard]] std::string_view text(SourceFile file) const { return files[file.index()].text; }

    [[nodiscard]] LineColumn lineColumn(SourceLocation location) const;
    // The text of one line without its line break.
    [[nodiscard]] std::string_view lineText(SourceFile file, std::uint32_t line) const;

private:
    struct File
    {
        std::string name;
        std::string text;
        std::vector<std::uint32_t> lineStarts;
    };

    std::vector<File> files;
};

enum class Severity : std::uint8_t
{
    Remark,
    Warning,
    Error
};

struct DiagnosticNote
{
    SourceLocation location;
    std::string message;
};

struct Diagnostic
{
    Severity severity = Severity::Error;
    SourceLocation location = {};
    std::string message;
    std::vector<DiagnosticNote> notes = {};
};

// Collects messages from any thread.
class Diagnostics
{
public:
    void report(Diagnostic diagnostic);

    void error(SourceLocation location, std::string message)
    {
        report({.severity = Severity::Error, .location = location, .message = std::move(message)});
    }

    void warning(SourceLocation location, std::string message)
    {
        report(
            {.severity = Severity::Warning, .location = location, .message = std::move(message)});
    }

    [[nodiscard]] bool hasErrors() const { return errorCount() != 0; }

    [[nodiscard]] std::size_t errorCount() const;

    // Moves all messages out, ordered by source position and then by content, so that the result
    // does not depend on thread timing. Errors are no longer counted afterwards.
    [[nodiscard]] std::vector<Diagnostic> take();

private:
    mutable std::mutex mutex;
    std::vector<Diagnostic> messages;
    std::size_t errors = 0;
};

// Formats a message with its file, line and the source text it refers to.
[[nodiscard]] std::string formatDiagnostic(const Diagnostic& diagnostic,
                                           const SourceManager& sources);

} // namespace blitz
