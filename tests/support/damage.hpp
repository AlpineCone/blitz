#pragma once

#include "support/test.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace blitz::testing
{

// All programs of a folder in a fixed order.
std::vector<std::string> readPrograms(const std::filesystem::path& folder);

// Changes one to three words or characters at random.
std::string damage(Random& random, std::string text);

} // namespace blitz::testing
