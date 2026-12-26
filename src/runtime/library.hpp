#pragma once

#include <string_view>

namespace blitz
{

// Two parts of one HIL module with the operations on numbers that processors do not have. The
// functions that start with `__blitz_` are listed in codegen/runtimeFunctions.hpp.
extern const std::string_view IntegerLibrary;
extern const std::string_view FloatLibrary;

} // namespace blitz
