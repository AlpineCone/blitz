#include "support/expectations.hpp"

#include "blitz/lil/operation.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>

namespace blitz::testing
{

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    std::erase(text, '\r'); // Git may have changed the line breaks.
    return text;
}

std::vector<std::filesystem::path> filesIn(const std::filesystem::path& folder)
{
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(folder))
    {
        files.push_back(entry.path());
    }
    std::ranges::sort(files);
    return files;
}

std::string describeOutcome(const lil::Outcome& outcome)
{
    std::string text;
    switch (outcome.kind)
    {
    case lil::OutcomeKind::Returned:
        for (const lil::RuntimeValue& value : outcome.values)
        {
            text += text.empty() ? "" : ", ";
            text += value.toString();
        }
        return text;
    case lil::OutcomeKind::Unwound:
        return "unwinds";
    case lil::OutcomeKind::Trapped:
        return std::format(
            "trap {}", lil::detailNames(
                           lil::DetailKind::TrapReason)[static_cast<std::size_t>(outcome.reason)]);
    case lil::OutcomeKind::Undefined:
        return "undefined " + outcome.message;
    case lil::OutcomeKind::LimitReached:
        return "limit " + outcome.message;
    case lil::OutcomeKind::Unsupported:
        return "unsupported " + outcome.message;
    }
    return text;
}

bool matches(std::string_view actual, std::string_view expected)
{
    const std::size_t space = expected.find(' ');
    const std::string_view first = expected.substr(0, space);
    const bool isMessage = first == "undefined" || first == "limit" || first == "unsupported";
    return isMessage ? actual.starts_with(first) && actual.ends_with(expected.substr(space + 1))
                     : actual == expected;
}

std::vector<Expectation> findExpectations(std::string_view text, std::string_view start,
                                          char beforeName)
{
    constexpr std::string_view marker = "\n// => ";
    std::vector<Expectation> found;
    for (std::size_t place = text.find(marker); place != std::string_view::npos;
         place = text.find(marker, place + 1))
    {
        const std::size_t begin = place + marker.size();
        const std::size_t end = text.find('\n', begin);
        const std::size_t declaration = text.find(start, end) + start.size();
        const std::size_t stop = text.find('(', declaration);
        const std::size_t name = text.rfind(beforeName, stop) + 1;
        found.push_back({.function = std::string(text.substr(name, stop - name)),
                         .outcome = std::string(text.substr(begin, end - begin))});
    }
    return found;
}

std::vector<WrongProgram> findWrongPrograms(std::string_view text)
{
    constexpr std::string_view marker = "\n---\n// error: ";
    std::vector<WrongProgram> programs;
    for (std::size_t start = text.find(marker); start != std::string_view::npos;)
    {
        const std::size_t begin = start + marker.size();
        const std::size_t end = text.find('\n', begin);
        const std::size_t next = text.find(marker, end);
        programs.push_back({.text = std::string(text.substr(end, next - end)) + "\n",
                            .error = std::string(text.substr(begin, end - begin))});
        start = next;
    }
    return programs;
}

} // namespace blitz::testing
