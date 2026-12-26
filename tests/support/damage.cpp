#include "support/damage.hpp"

#include "support/expectations.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace blitz::testing
{
namespace
{

// A piece of text between two spaces or line breaks.
std::pair<std::size_t, std::size_t> anyWord(Random& random, const std::string& text)
{
    const std::size_t start = text.find_first_not_of(" \n", random.below(text.size()));
    const std::size_t begin = start == std::string::npos ? text.find_first_not_of(" \n") : start;
    const std::size_t end = std::min(text.find_first_of(" \n", begin), text.size());
    return {begin, end - begin};
}

void damageOnce(Random& random, std::string& text)
{
    const auto [start, length] = anyWord(random, text);
    const auto [otherStart, otherLength] = anyWord(random, text);
    const std::string other = text.substr(otherStart, otherLength);
    switch (random.below(5))
    {
    case 0:
        text.erase(start, length);
        break;
    case 1:
        text.insert(start, other + " ");
        break;
    case 2:
        text.erase(start + random.below(length), 1);
        break;
    case 3:
    {
        constexpr std::string_view characters = "(){}<>[],:=*%@.-0129ian\"\\/";
        text.insert(start + random.below(length), 1, characters[random.below(characters.size())]);
        break;
    }
    default:
        text.replace(start, length, other);
        break;
    }
}

} // namespace

std::string damage(Random& random, std::string text)
{
    for (std::uint64_t count = 1 + random.below(3); count > 0; --count)
    {
        damageOnce(random, text);
    }
    return text;
}

std::vector<std::string> readPrograms(const std::filesystem::path& folder)
{
    std::vector<std::string> programs;
    for (const std::filesystem::path& path : filesIn(folder))
    {
        programs.push_back(readFile(path));
    }
    return programs;
}

} // namespace blitz::testing
