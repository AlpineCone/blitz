#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>

namespace blitz::testing
{

template <typename T>
std::string describe(const T& value)
{
    if constexpr (std::is_enum_v<T>)
    {
        return std::format("{}", static_cast<std::int64_t>(value));
    }
    else if constexpr (std::formattable<T, char>)
    {
        return std::format("{}", value);
    }
    else
    {
        return "<value>";
    }
}

// Passed to every test to record what it finds.
class Test
{
public:
    // Returns the condition, so a test can stop when going on makes no sense.
    bool expect(bool condition, std::string_view message = "expectation failed",
                std::source_location where = std::source_location::current());

    template <typename Actual, typename Expected>
    bool expectEqual(const Actual& actual, const Expected& expected, std::string_view message = "",
                     std::source_location where = std::source_location::current())
    {
        if (actual == expected) [[likely]]
        {
            ++checks;
            return true;
        }
        return expect(false,
                      std::format("{}{}got {}, expected {}", message, message.empty() ? "" : ": ",
                                  describe(actual), describe(expected)),
                      where);
    }

    [[nodiscard]] std::size_t checkCount() const { return checks; }

    [[nodiscard]] std::size_t failureCount() const { return failures; }

private:
    std::size_t checks = 0;
    std::size_t failures = 0;
};

// Define one of these at namespace scope to add a test:
//     const TestCase AddWraps("WideInt: addition wraps", [](Test& test) { ... });
class TestCase
{
public:
    using Body = void (*)(Test&);
    TestCase(const char* testName, Body testBody);

    const char* name;
    Body body;
    TestCase* next;
};

// A small generator with a fixed seed, so that every run tests the same values.
class Random
{
public:
    explicit Random(std::uint64_t seed) : state(seed) {}

    std::uint64_t next()
    {
        state += 0x9e3779b97f4a7c15ULL; // The SplitMix64 generator.
        std::uint64_t value = state;
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    std::uint64_t below(std::uint64_t limit) { return next() % limit; }

    bool flip() { return (next() & 1) != 0; }

private:
    std::uint64_t state;
};

} // namespace blitz::testing
