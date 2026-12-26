#include "blitz/base/smallVector.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace blitz::testing
{
namespace
{

const TestCase MatchesStandard("SmallVector: behaves like std::vector", [](Test& test)
{
    Random random(2);
    SmallVector<std::string, 3> actual;
    std::vector<std::string> expected;
    for (int round = 0; round < 20000; ++round)
    {
        // Long texts live on the heap, so sanitizers see any lifetime mistake.
        const std::string text(random.below(40), static_cast<char>('a' + random.below(26)));
        switch (random.below(8))
        {
        case 0:
            if (!expected.empty())
            {
                test.expectEqual(actual.pop(), expected.back());
                expected.pop_back();
            }
            break;
        case 1:
        {
            const std::size_t size = random.below(12);
            actual.resize(size);
            expected.resize(size);
            break;
        }
        case 2:
        {
            SmallVector<std::string, 3> copy = actual;
            actual = std::move(copy);
            break;
        }
        case 3:
        {
            SmallVector<std::string, 3> moved = std::move(actual);
            actual.clear(); // NOLINT(bugprone-use-after-move): moving leaves it empty.
            actual = moved;
            break;
        }
        case 4:
            if (!expected.empty())
            { // An item of the vector itself, also while it grows.
                const std::size_t index = random.below(expected.size());
                actual.push(actual[index]);
                expected.push_back(std::string(expected[index]));
            }
            break;
        default:
            actual.push(text);
            expected.push_back(text);
        }
        if (!test.expect(std::ranges::equal(actual, expected), "contents differ"))
        {
            return;
        }
    }
});

const TestCase NoInline("SmallVector: works without inline space", [](Test& test)
{
    SmallVector<int, 0> values;
    for (int value = 0; value < 100; ++value)
    {
        values.push(value);
    }
    const SmallVector<int, 0> moved = std::move(values);
    test.expectEqual(moved.size(), 100U);
    test.expectEqual(moved.back(), 99);
    test.expect(values.empty()); // NOLINT(bugprone-use-after-move): the state is documented.
});

} // namespace
} // namespace blitz::testing
