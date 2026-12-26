#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/smallVector.hpp"

#include <cstdint>
#include <string_view>

namespace blitz::lil
{

enum class TokenKind : std::uint8_t
{
    End,
    Word,        // `add.i32.nuw`, `entry`, or the rest of an operation such as `.volatile`
    Number,      // `42`, `-1.5e3`, `0x1p-2`, `-inf`, `4n`
    Local,       // `%name`, including the sign
    Global,      // `@name` or `@"name"`, including the sign
    BlockNumber, // `.3`
    Text,        // `"..."`, including the quotes
    Arrow,       // `->`
    Ellipsis,    // `...`
    Punctuation, // One character
    Invalid
};

struct Token
{
    TokenKind kind = TokenKind::End;
    bool startsLine = false;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

// Splits a whole file. The last token has the kind End.
[[nodiscard]] SmallVector<Token, 0> tokenize(std::string_view text);

} // namespace blitz::lil
