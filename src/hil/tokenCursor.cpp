#include "hil/tokenCursor.hpp"

#include <utility>

namespace blitz::hil
{
namespace
{

int hexDigit(char character)
{
    if (character >= '0' && character <= '9')
    {
        return character - '0';
    }
    const char lower = static_cast<char>(character | 0x20);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

} // namespace

bool TokenCursor::expect(std::string_view sign)
{
    return accept(sign) || failExpecting(std::format("`{}`", sign));
}

std::string_view TokenCursor::expectName(std::string_view wanted)
{
    const std::string_view name = nameOf(peek());
    if (!isAt(TokenKind::Word))
    {
        failExpecting(wanted);
        return {};
    }
    if (isKeyword(spelling(peek())))
    {
        fail(currentLocation(),
             std::format("expected {}, but `{}` has another meaning", wanted, name));
        return {};
    }
    advance();
    return name;
}

bool TokenCursor::fail(SourceLocation location, std::string message)
{
    if (!isFailed)
    {
        diagnostics.error(location, std::move(message));
    }
    isFailed = true;
    position = tokens.size() - 1;
    return false;
}

bool TokenCursor::failExpecting(std::string_view wanted)
{
    const Token& token = peek();
    return fail(locationOf(token),
                token.kind == TokenKind::End
                    ? std::format("expected {}, but the file ends here", wanted)
                    : std::format("expected {}, got `{}`", wanted, spelling(token)));
}

std::string TokenCursor::decode(const Token& token)
{
    const std::string_view quoted = spelling(token);
    const std::string_view content = quoted.substr(1, quoted.size() - 2);
    std::string result;
    for (std::size_t index = 0; index < content.size(); ++index)
    {
        if (content[index] != '\\')
        {
            result += content[index];
            continue;
        }
        const char escape = content[++index];
        constexpr std::string_view letters = "ntr0'\"\\";
        constexpr std::string_view meanings("\n\t\r\0'\"\\", 7);
        if (const std::size_t found = letters.find(escape); found != std::string_view::npos)
        {
            result += meanings[found];
            continue;
        }
        const int high = index + 1 < content.size() ? hexDigit(content[index + 1]) : -1;
        const int low = index + 2 < content.size() ? hexDigit(content[index + 2]) : -1;
        if (escape != 'x' || high < 0 || low < 0)
        {
            fail(locationOf(token), std::format("`\\{}` has no meaning here", escape));
            return {};
        }
        result += static_cast<char>(high * 16 + low);
        index += 2;
    }
    return result;
}

} // namespace blitz::hil
