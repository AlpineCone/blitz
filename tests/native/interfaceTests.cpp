// Links compiled LIL with C++ and calls in both directions. This checks the calling convention
// and that other linkers understand the object files.

#include "support/test.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace
{

struct Pair
{
    std::int64_t first;
    std::int64_t second;
};

struct MixedPair
{
    double first;
    std::int64_t second;
};

struct Large
{
    std::int64_t words[3];
};

__extension__ using Wide = __int128;

struct Huge
{
    std::int64_t words[25];
};

} // namespace

extern "C"
{

    using Mix = std::int64_t(std::int8_t, float, std::uint16_t, double, std::int64_t, const char*,
                             std::int32_t, std::uint8_t, std::int32_t, float, std::int16_t,
                             std::int64_t);
    using Floats = double(double, double, double, double, double, double, double, double, double,
                          float, double);

    int CppCounter = 100;
    thread_local constinit int CppThreadCounter = 5;

    std::int64_t cppMix(std::int8_t a, float b, std::uint16_t c, double d, std::int64_t e,
                        const char* f, std::int32_t g, std::uint8_t h, std::int32_t i, float j,
                        std::int16_t k, std::int64_t l)
    {
        return a + static_cast<std::int64_t>(b * 2) + c + static_cast<std::int64_t>(d * 4) + e +
               f[0] + g + h + i + static_cast<std::int64_t>(j * 8) + k + l;
    }

    double cppFloats(double a, double b, double c, double d, double e, double f, double g, double h,
                     double i, float j, double k)
    {
        return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i +
               10 * static_cast<double>(j) + 11 * k;
    }

    Pair cppPair(std::int64_t a, std::int64_t b)
    {
        return {a - b, a + b};
    }

    MixedPair cppMixedPair(double a, std::int64_t b)
    {
        return {a / 2, b * 2};
    }

    std::int64_t cppByValue(std::int32_t before, Large large, std::int32_t after)
    {
        const std::int64_t result =
            before + 10 * large.words[0] + 100 * large.words[1] + 1000 * large.words[2] + after;
        large.words[0] = 0;
        return result;
    }

    Large cppReturnsLarge(std::int64_t start)
    {
        return {{start, start + 1, start + 2}};
    }

    int cppIsAligned(std::int64_t)
    {
        return static_cast<int>(reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)) % 16 ==
                                0);
    }

    std::int64_t cppSum(Huge huge, int extra)
    {
        std::int64_t sum = extra;
        for (const std::int64_t word : huge.words)
        {
            sum = sum * 3 + word;
        }
        return sum;
    }

    using Ordered = std::int64_t(std::int64_t, double, std::int64_t, std::int64_t, std::int64_t,
                                 std::int64_t, std::int64_t, std::int64_t, const void*);

    std::int64_t cppOrder(std::int64_t a, double b, std::int64_t c, std::int64_t d, std::int64_t e,
                          std::int64_t f, std::int64_t g, std::int64_t h, const void* self)
    {
        std::int64_t digits = 0;
        for (const std::int64_t digit :
             {a, static_cast<std::int64_t>(b), c, d, e, f, g, h,
              static_cast<std::int64_t>(self == reinterpret_cast<const void*>(&cppOrder))})
        {
            digits = digits * 10 + digit;
        }
        return digits;
    }

    std::int64_t lilTailCallThroughMemory(std::int64_t a, double b, std::int64_t c, std::int64_t d,
                                          std::int64_t e, std::int64_t f, std::int64_t g,
                                          std::int64_t h, Ordered* callee);
    std::int64_t lilPassesHuge(Huge huge);
    Mix lilMix;
    Floats lilFloats;
    Pair lilPair(std::int64_t a, std::int64_t b);
    MixedPair lilMixedPair(double a, std::int64_t b);
    std::int64_t lilByValue(std::int32_t before, Large large, std::int32_t after);
    Large lilReturnsLarge(std::int64_t start);
    int lilAligned(std::int64_t size);
    int lilFormat(char* buffer, std::int64_t size);
    std::int64_t lilCallsBack(std::int64_t (*callback)(std::int64_t), std::int64_t a);
    int lilCounters();
    Pair lilTailCall(std::int64_t a, std::int64_t b);
    Wide lilDivide(Wide a, Wide b);

    extern int LilCounter;
    extern thread_local constinit int LilThreadCounter;
    extern const void* const LilTable[3];

} // extern "C"

namespace blitz::testing
{
namespace
{

const TestCase Arguments("Native: arguments pass between LIL and C++", [](Test& test)
{
    test.expectEqual(lilMix(-3, 1.5F, 60000, -2.25, 1LL << 40, "A", -7, 250, 11, 0.5F, -300, 99),
                     cppMix(-3, 1.5F, 60000, -2.25, 1LL << 40, "A", -7, 250, 11, 0.5F, -300, 99) +
                         1);
    test.expectEqual(lilFloats(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11),
                     cppFloats(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11) + 11);

    Large large{{1, 2, 3}};
    test.expectEqual(lilByValue(4, large, 5), 4 + 10 + 300 + 3000 + 5);
    test.expectEqual(large.words[1], 2);

    Huge huge = {};
    for (std::int64_t word = 0; word < 25; ++word)
    {
        huge.words[word] = word * word;
    }
    Huge changed = huge;
    changed.words[24] = 7;
    test.expectEqual(lilPassesHuge(huge), cppSum(changed, 1));
    test.expectEqual(lilTailCallThroughMemory(1, 2, 3, 4, 5, 6, 7, 8, cppOrder), 827654311);
});

const TestCase Results("Native: results pass between LIL and C++", [](Test& test)
{
    const Pair pair = lilPair(3, 10);
    test.expectEqual(pair.first, 13);
    test.expectEqual(pair.second, 7);
    const MixedPair mixed = lilMixedPair(5.0, 21);
    test.expectEqual(mixed.first, 2.5);
    test.expectEqual(mixed.second, 43);
    const Large large = lilReturnsLarge(50);
    test.expectEqual(large.words[0], 50);
    test.expectEqual(large.words[1], 51);
    test.expectEqual(large.words[2], 104);
    const Pair last = lilTailCall(9, 4);
    test.expectEqual(last.first, 5);
    test.expectEqual(last.second, 13);
});

const TestCase Calls("Native: LIL calls C functions as the convention requires", [](Test& test)
{
    for (std::int64_t size = 8; size < 64; size += 8)
    {
        test.expectEqual(lilAligned(size), 1);
    }
    std::array<char, 64> buffer = {};
    lilFormat(buffer.data(), buffer.size());
    test.expectEqual(std::string_view(buffer.data()),
                     std::string_view("-5 2.500 word 1234567890123 0.5"));

    // The compiler keeps these in registers that the calls must not change.
    std::int64_t kept = 1;
    std::int64_t sum = 0;
    for (std::int64_t round = 0; round < 10; ++round)
    {
        const std::int64_t expected = (round * 3 + 1) + (round + 5 + 1) + round * 3 * (round + 5);
        const auto callback = [](std::int64_t value) { return value + 1; };
        test.expectEqual(lilCallsBack(callback, round), expected);
        kept = kept * 3 + round;
        sum += kept ^ round;
    }
    test.expectEqual(sum, 110678);
});

const TestCase Helpers("Native: objects bring the functions that they need", [](Test& test)
{
    const Wide left = -(Wide{7} << 90) + 12345;
    const Wide right = Wide{987654321} << 20;
    test.expect(lilDivide(left, right) == left / right);
    test.expect(lilDivide(left, -3) == left / -3);
});

const TestCase Variables("Native: LIL and C++ share variables", [](Test& test)
{
    LilCounter = 8;
    test.expectEqual(LilThreadCounter, 9);
    LilThreadCounter = 20;
    test.expectEqual(lilCounters(), 121);
    test.expectEqual(CppCounter, 101);
    test.expectEqual(CppThreadCounter, 15);
    test.expect(LilTable[0] == reinterpret_cast<const void*>(&lilMix));
    test.expect(LilTable[1] == reinterpret_cast<const void*>(&cppPair));
    test.expect(LilTable[2] == &LilCounter);
});

} // namespace
} // namespace blitz::testing
