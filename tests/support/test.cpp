#include "support/test.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace blitz::testing
{
namespace
{

TestCase*& firstTest()
{
    static TestCase* first = nullptr;
    return first;
}

} // namespace

TestCase::TestCase(const char* testName, Body testBody)
    : name(testName), body(testBody), next(firstTest())
{
    firstTest() = this;
}

bool Test::expect(bool condition, std::string_view message, std::source_location where)
{
    ++checks;
    if (!condition)
    {
        constexpr std::size_t mostShown = 10;
        if (failures++ < mostShown)
        {
            std::printf("    %s:%u: %.*s\n", where.file_name(), static_cast<unsigned>(where.line()),
                        static_cast<int>(message.size()), message.data());
        }
    }
    return condition;
}

} // namespace blitz::testing

// Runs all tests, or only those whose name contains the first argument.
int main(int argumentCount, char** arguments)
{
    using namespace blitz::testing;
    const char* filter = argumentCount > 1 ? arguments[1] : "";

    std::vector<const TestCase*> tests;
    for (const TestCase* test = firstTest(); test != nullptr; test = test->next)
    {
        if (std::strstr(test->name, filter) != nullptr)
        {
            tests.push_back(test);
        }
    }
    std::ranges::sort(tests, {}, [](const TestCase* test) { return std::string_view(test->name); });

    std::size_t failed = 0;
    std::size_t checks = 0;
    for (const TestCase* item : tests)
    {
        Test test;
        item->body(test);
        checks += test.checkCount();
        if (test.failureCount() != 0)
        {
            ++failed;
            std::printf("FAILED %s (%zu of %zu checks)\n", item->name, test.failureCount(),
                        test.checkCount());
        }
    }
    std::printf("%zu tests, %zu checks, %zu failed\n", tests.size(), checks, failed);
    return failed == 0 && !tests.empty() ? 0 : 1;
}
