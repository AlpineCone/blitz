#pragma once

#include <string>
#include <string_view>

namespace blitz
{

// Whether the word belongs to HIL, so that nothing else can have it as a name.
[[nodiscard]] bool isKeyword(std::string_view word);

// The name as written in HIL: in backquotes if it could be read as something else.
[[nodiscard]] std::string quoteName(std::string_view name);

} // namespace blitz
