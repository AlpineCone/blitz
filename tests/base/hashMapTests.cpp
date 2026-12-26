#include "blitz/base/hashMap.hpp"
#include "support/test.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace blitz::testing
{
namespace
{

const TestCase MatchesStandard("HashMap: behaves like std::unordered_map", [](Test& test)
{
    Random random(3);
    HashMap<std::uint64_t, std::uint64_t> actual;
    std::unordered_map<std::uint64_t, std::uint64_t> expected;
    for (int round = 0; round < 200000; ++round)
    {
        const std::uint64_t key = random.below(2000);
        switch (random.below(4))
        {
        case 0:
            test.expectEqual(actual.erase(key), expected.erase(key) != 0);
            break;
        case 1:
            actual[key] = static_cast<std::uint64_t>(round);
            expected[key] = static_cast<std::uint64_t>(round);
            break;
        case 2:
            test.expectEqual(actual.insert(key, 7).inserted, expected.emplace(key, 7).second);
            break;
        default:
        {
            const std::uint64_t* found = actual.find(key);
            const auto wanted = expected.find(key);
            if (test.expectEqual(found != nullptr, wanted != expected.end()) && found != nullptr)
            {
                test.expectEqual(*found, wanted->second);
            }
        }
        }
        test.expectEqual(actual.size(), expected.size());
    }
    for (const auto& [key, value] : actual)
    {
        test.expectEqual(expected.at(key), value);
    }
});

const TestCase Order("HashMap: iterates in insertion order", [](Test& test)
{
    HashMap<std::string_view, int> map;
    map.insert("zebra", 1);
    map.insert("apple", 2);
    map.insert("mango", 3);
    std::string order;
    for (const auto& [key, value] : map)
    {
        order += key;
        order += ' ';
    }
    test.expectEqual(order, "zebra apple mango ");
});

const TestCase StableHashes("Hash: never changes between hosts", [](Test& test)
{
    // Object files and caches store these, so a change needs a new
    // format version.
    test.expectEqual(hashValue(std::string_view("blitz")), 0xb9ddfa358977b489U);
    test.expectEqual(hashValue(std::uint32_t{42}), 0x158c785f17b458ddU);
});

} // namespace
} // namespace blitz::testing
