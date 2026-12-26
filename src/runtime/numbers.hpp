#pragma once

#include <string_view>

namespace blitz
{

// A HIL module with the operations on numbers that processors do not have. Its functions are
// listed in codegen/runtimeFunctions.hpp.
extern const std::string_view NumberLibrary;

} // namespace blitz
