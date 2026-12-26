#include "blitz/base/diagnostics.hpp"

#include <algorithm>
#include <compare>
#include <format>
#include <limits>
#include <tuple>

namespace blitz
{
namespace
{

std::string_view severityName(Severity severity)
{
    switch (severity)
    {
    case Severity::Remark:
        return "remark";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    }
    return "message";
}

void formatMessage(std::string& output, std::string_view kind, SourceLocation location,
                   std::string_view message, const SourceManager& sources)
{
    if (!location.isValid())
    {
        output += std::format("{}: {}\n", kind, message);
        return;
    }
    const LineColumn position = sources.lineColumn(location);
    const std::string_view line = sources.lineText(location.file, position.line);
    output += std::format("{}:{}:{}: {}: {}\n", sources.name(location.file), position.line,
                          position.column, kind, message);

    const std::string gutter = std::format("{:>5} | ", position.line);
    output += gutter;
    output += line;
    output += '\n';
    output.append(gutter.size() - 2, ' ');
    output += "| ";
    // Repeat tabs so that the marker lines up whatever the tab width is.
    const std::size_t start = std::min<std::size_t>(position.column - 1, line.size());
    for (const char character : line.substr(0, start))
    {
        output += character == '\t' ? '\t' : ' ';
    }
    output += '^';
    const std::size_t marked = std::min<std::size_t>(location.length, line.size() - start);
    if (marked > 1)
    {
        output.append(marked - 1, '~');
    }
    output += '\n';
}

} // namespace

SourceFile SourceManager::addFile(std::string name, std::string text)
{
    check(text.size() < std::numeric_limits<std::uint32_t>::max(), "source file is too large");
    std::vector<std::uint32_t> lineStarts{0};
    for (std::size_t offset = 0; offset < text.size(); ++offset)
    {
        if (text[offset] == '\n')
        {
            lineStarts.push_back(static_cast<std::uint32_t>(offset + 1));
        }
    }
    files.push_back({std::move(name), std::move(text), std::move(lineStarts)});
    return SourceFile{files.size() - 1};
}

LineColumn SourceManager::lineColumn(SourceLocation location) const
{
    const std::vector<std::uint32_t>& starts = files[location.file.index()].lineStarts;
    const auto next = std::ranges::upper_bound(starts, location.offset);
    return {.line = static_cast<std::uint32_t>(next - starts.begin()),
            .column = location.offset - *(next - 1) + 1};
}

std::string_view SourceManager::lineText(SourceFile file, std::uint32_t line) const
{
    const File& source = files[file.index()];
    const std::size_t start = source.lineStarts[line - 1];
    std::string_view text = std::string_view(source.text).substr(start);
    text = text.substr(0, text.find('\n'));
    if (text.ends_with('\r'))
    {
        text.remove_suffix(1);
    }
    return text;
}

void Diagnostics::report(Diagnostic diagnostic)
{
    const std::scoped_lock lock(mutex);
    if (diagnostic.severity == Severity::Error)
    {
        ++errors;
    }
    messages.push_back(std::move(diagnostic));
}

std::size_t Diagnostics::errorCount() const
{
    const std::scoped_lock lock(mutex);
    return errors;
}

std::vector<Diagnostic> Diagnostics::take()
{
    std::vector<Diagnostic> result;
    {
        const std::scoped_lock lock(mutex);
        result = std::exchange(messages, {});
        errors = 0;
    }
    const auto noteKey = [](const DiagnosticNote& note)
    { return std::tie(note.location.file, note.location.offset, note.message); };
    std::ranges::sort(result, [&](const Diagnostic& left, const Diagnostic& right)
    {
        const auto key = [](const Diagnostic& item)
        {
            return std::tie(item.location.file, item.location.offset, item.location.length,
                            item.severity, item.message);
        };
        if (const auto order = key(left) <=> key(right); order != 0)
        {
            return order < 0;
        }
        return std::ranges::lexicographical_compare(left.notes, right.notes, {}, noteKey, noteKey);
    });
    return result;
}

std::string formatDiagnostic(const Diagnostic& diagnostic, const SourceManager& sources)
{
    std::string output;
    formatMessage(output, severityName(diagnostic.severity), diagnostic.location,
                  diagnostic.message, sources);
    for (const DiagnosticNote& note : diagnostic.notes)
    {
        formatMessage(output, "note", note.location, note.message, sources);
    }
    return output;
}

} // namespace blitz
