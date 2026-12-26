#include "types/names.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace blitz
{
namespace
{

constexpr auto Keywords = std::to_array<std::string_view>({
    "align",       "as",       "asm",   "bf16",    "bool",   "break", "case",        "catch",
    "const",       "continue", "coro",  "defer",   "else",   "enum",  "error",       "export",
    "extern",      "f128",     "f16",   "f32",     "f64",    "f80",   "fallthrough", "false",
    "fn",          "for",      "goto",  "hidden",  "if",     "in",    "is",          "isize",
    "match",       "module",   "move",  "mut",     "never",  "null",  "once",        "own",
    "packed",      "raw",      "ref",   "reorder", "return", "safe",  "struct",      "switch",
    "threadlocal", "true",     "try",   "uninit",  "union",  "usize", "variant",     "void",
    "weak",        "while",    "yield",
});

static_assert(std::ranges::is_sorted(Keywords));

} // namespace

bool isKeyword(std::string_view word)
{
    if (std::ranges::binary_search(Keywords, word))
    {
        return true;
    }
    // Integer types, such as `u32`.
    return word.size() > 1 && (word[0] == 'i' || word[0] == 'u') &&
           word.find_first_not_of("0123456789", 1) == std::string_view::npos;
}

std::string quoteName(std::string_view name)
{
    const bool isPlain = !name.empty() && (name[0] < '0' || name[0] > '9') && !isKeyword(name) &&
                         std::ranges::all_of(name, [](char character)
    {
        const char lower = static_cast<char>(character | 0x20);
        return (lower >= 'a' && lower <= 'z') || character == '_' ||
               (character >= '0' && character <= '9');
    });
    return isPlain ? std::string(name) : "`" + std::string(name) + "`";
}

std::string countOf(std::uint64_t count, std::string_view thing)
{
    return std::format("{} {}{}", count, thing, count == 1 ? "" : "s");
}

} // namespace blitz
