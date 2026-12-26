#pragma once

#include "object/elf.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

namespace elf = object::elf;

struct VersionRule
{
    std::string pattern; // May contain `*` and `?`.
    std::uint16_t version;
};

// Which symbols a library exports, and under which version.
struct VersionScript
{
    std::vector<std::string> names;     // Of the versions, starting with number 2.
    std::vector<std::uint16_t> parents; // The version that each one extends, or 0.
    std::map<std::string, std::uint16_t, std::less<>> exact;
    std::vector<VersionRule> rules;

    // The version that the rules give to a name. `GlobalVersion` if none fits.
    [[nodiscard]] std::uint16_t versionOf(std::string_view name) const;
};

// Whether a pattern with `*` and `?` fits the whole name.
[[nodiscard]] bool matches(std::string_view pattern, std::string_view name);

[[nodiscard]] std::expected<VersionScript, std::string> parseVersionScript(std::string_view text);

} // namespace blitz::link
