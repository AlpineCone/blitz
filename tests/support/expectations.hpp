#pragma once

#include "blitz/lil/interpreter.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// What tests with program files share. The files say in comments what has to happen.
namespace blitz::testing
{

std::string readFile(const std::filesystem::path& path);
// The files of a folder in a fixed order.
std::vector<std::filesystem::path> filesIn(const std::filesystem::path& folder);

// The results, or how else the call ended, such as `trap overflow`.
std::string describeOutcome(const lil::Outcome& outcome);
// The start must match. The place in front of a message may be left out.
bool matches(std::string_view actual, std::string_view expected);

struct Expectation
{
    std::string function;
    std::string outcome;
};

// Finds every `// => outcome` line and the name of the function after it. The declaration begins
// with `start`, and `beforeName` is the last character in front of the name.
std::vector<Expectation> findExpectations(std::string_view text, std::string_view start,
                                          char beforeName);

// Programs that are separated by `---`, each with the message that it has to cause.
struct WrongProgram
{
    std::string text;
    std::string error;
};

std::vector<WrongProgram> findWrongPrograms(std::string_view text);

} // namespace blitz::testing
