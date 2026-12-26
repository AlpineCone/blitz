#include "link/versionScript.hpp"

#include <algorithm>
#include <format>
#include <optional>

namespace blitz::link
{

bool matches(std::string_view pattern, std::string_view name)
{
    // Goes back to the last star when the rest does not fit.
    std::size_t place = 0;
    std::size_t position = 0;
    std::size_t star = std::string_view::npos;
    std::size_t afterStar = 0;
    while (position < name.size())
    {
        if (place < pattern.size() && (pattern[place] == '?' || pattern[place] == name[position]) &&
            pattern[place] != '*')
        {
            ++place;
            ++position;
        }
        else if (place < pattern.size() && pattern[place] == '*')
        {
            star = place++;
            afterStar = position;
        }
        else if (star != std::string_view::npos)
        {
            place = star + 1;
            position = ++afterStar;
        }
        else
        {
            return false;
        }
    }
    return pattern.find_first_not_of('*', place) == std::string_view::npos;
}

std::uint16_t VersionScript::versionOf(std::string_view name) const
{
    if (const auto known = exact.find(name); known != exact.end())
    {
        return known->second;
    }
    // More precise patterns win over the one that fits everything.
    const VersionRule* found = nullptr;
    for (const VersionRule& rule : rules)
    {
        if (rule.pattern != "*" && matches(rule.pattern, name))
        {
            return rule.version;
        }
        found = rule.pattern == "*" ? &rule : found;
    }
    return found != nullptr ? found->version : elf::GlobalVersion;
}

namespace
{

class Parser
{
public:
    explicit Parser(std::string_view content) : text(content) {}

    std::expected<VersionScript, std::string> run()
    {
        while (!next().empty())
        {
            if (!parseVersion())
            {
                return std::unexpected(
                    std::format("the version script is not valid at `{}`", word));
            }
        }
        return std::move(script);
    }

private:
    std::string_view next()
    {
        for (;;)
        {
            text.remove_prefix(std::min(text.find_first_not_of("\t\r\n "), text.size()));
            const bool isBlock = text.starts_with("/*");
            if (!isBlock && !text.starts_with('#'))
            {
                break;
            }
            const std::string_view close = isBlock ? "*/" : "\n";
            const std::size_t end = text.find(close, 1);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + close.size());
        }
        std::size_t length = 0;
        if (text.starts_with('"'))
        {
            length = std::min(text.find('"', 1), text.size() - 1) + 1;
        }
        else if (!text.empty())
        {
            constexpr std::string_view marks = "{};";
            length = marks.contains(text.front())
                         ? 1
                         : std::min(text.find_first_of("{};\"\t\r\n "), text.size());
        }
        word = text.substr(0, length);
        text.remove_prefix(length);
        return word;
    }

    // `NAME { global: a; b*; local: *; } PARENT;`. The name is optional.
    bool parseVersion()
    {
        std::uint16_t version = elf::GlobalVersion;
        if (word != "{")
        {
            script.names.emplace_back(word);
            script.parents.push_back(0);
            version = static_cast<std::uint16_t>(script.names.size() + 1);
            next();
        }
        if (word != "{")
        {
            return false;
        }
        next();
        if (!parsePatterns(version))
        {
            return false;
        }
        if (next() != ";")
        {
            const auto parent = std::ranges::find(script.names, word);
            if (parent == script.names.end() || version == elf::GlobalVersion)
            {
                return false;
            }
            script.parents.back() = static_cast<std::uint16_t>(parent - script.names.begin() + 2);
            next();
        }
        return word == ";";
    }

    // Reads up to the closing brace.
    bool parsePatterns(std::uint16_t version)
    {
        std::uint16_t current = version;
        while (word != "}")
        {
            if (word.empty() || word == "{" || word == ";")
            {
                return false;
            }
            std::string_view name = word;
            next();
            if (name.ends_with(':') || word == ":")
            {
                name = name.substr(0, name.find(':'));
                current = name == "local" ? elf::LocalVersion : version;
                if (name != "local" && name != "global")
                {
                    return false;
                }
                if (word == ":")
                {
                    next();
                }
                continue;
            }
            if (name == "extern")
            {
                return parseForeign();
            }
            addPattern(name, current);
            if (word == ";")
            {
                next();
            }
            else if (word != "}")
            {
                return false;
            }
        }
        return true;
    }

    // Names of C++ functions as people write them are not supported.
    static bool parseForeign() { return false; }

    void addPattern(std::string_view name, std::uint16_t version)
    {
        if (name.starts_with('"'))
        {
            script.exact.emplace(name.substr(1, name.size() - 2), version);
        }
        else if (name.find_first_of("*?") == std::string_view::npos)
        {
            script.exact.emplace(name, version);
        }
        else
        {
            script.rules.push_back({std::string(name), version});
        }
    }

    std::string_view text;
    std::string_view word;
    VersionScript script;
};

} // namespace

std::expected<VersionScript, std::string> parseVersionScript(std::string_view text)
{
    return Parser(text).run();
}

} // namespace blitz::link
