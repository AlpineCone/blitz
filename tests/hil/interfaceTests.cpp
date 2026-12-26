// Links compiled HIL with C++ and passes structs in both directions.

#include "support/test.hpp"

#include <cstdint>

namespace
{

struct Pair
{
    std::int32_t a;
    std::int32_t b;
};

struct Bytes
{
    std::uint8_t items[3];
};

struct Floats
{
    float x;
    float y;
    float z;
};

struct Doubles
{
    double x;
    double y;
};

struct Mixed
{
    double number;
    std::int32_t count;
};

struct Late
{
    std::int32_t a;
    float b;
    double c;
};

struct Padded
{
    std::uint8_t kind;
    std::int16_t value;
    std::int64_t last;
};

struct Pointers
{
    const char* text;
    Pair* pair;
};

struct Large
{
    std::int64_t a;
    std::int64_t b;
    std::uint8_t c;
};

struct Nested
{
    Pair pair;
    Floats floats;
};

struct Flags
{
    bool first;
    bool second;
    std::int8_t number;
};

union Either
{
    float number;
    std::int64_t bits;
};

struct __attribute__((packed)) Tight
{
    std::uint8_t kind;
    std::int32_t value;
};

struct Single
{
    double value;
};

std::int64_t whole(double number)
{
    return static_cast<std::int64_t>(number);
}

} // namespace

extern "C"
{

    std::int64_t cppPair(Pair v, std::int64_t n)
    {
        return v.a * std::int64_t{1000} + v.b + n;
    }

    Pair cppMakePair(std::int64_t n)
    {
        return {static_cast<std::int32_t>(n), static_cast<std::int32_t>(-n)};
    }

    std::int64_t cppBytes(std::int64_t n, Bytes v)
    {
        return n + v.items[0] * std::int64_t{10000} + v.items[1] * std::int64_t{100} + v.items[2];
    }

    Bytes cppMakeBytes(std::int64_t n)
    {
        return {{static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n + 1),
                 static_cast<std::uint8_t>(n + 2)}};
    }

    std::int64_t cppFloats(Floats v, float n, Floats w)
    {
        return whole(v.x + v.y * 2 + v.z * 4 + n * 8 + w.x * 16 + w.y * 32 + w.z * 64);
    }

    Floats cppMakeFloats(std::int64_t n)
    {
        return {static_cast<float>(n), static_cast<float>(n) + 0.5F, static_cast<float>(n) * 2};
    }

    std::int64_t cppDoubles(Doubles v, Doubles w)
    {
        return whole(v.x + v.y * 10 + w.x * 100 + w.y * 1000);
    }

    Doubles cppMakeDoubles(std::int64_t n)
    {
        return {static_cast<double>(n), static_cast<double>(n) + 0.5};
    }

    std::int64_t cppMixed(Mixed v)
    {
        return whole(v.number * 4) + v.count;
    }

    Mixed cppMakeMixed(std::int64_t n)
    {
        return {static_cast<double>(n) + 0.25, static_cast<std::int32_t>(n)};
    }

    std::int64_t cppLate(Late v)
    {
        return v.a + whole(v.b * 2) * 100 + whole(v.c * 4) * 10000;
    }

    Late cppMakeLate(std::int64_t n)
    {
        return {static_cast<std::int32_t>(n), static_cast<float>(n) + 0.5F,
                static_cast<double>(n) + 0.25};
    }

    std::int64_t cppPadded(Padded v)
    {
        return v.kind + v.value * 10 + v.last * 100;
    }

    Padded cppMakePadded(std::int64_t n)
    {
        return {static_cast<std::uint8_t>(n), static_cast<std::int16_t>(-n), n * 3};
    }

    std::int64_t cppPointers(Pointers v)
    {
        return v.text[0] + (v.pair != nullptr ? v.pair->b : 0);
    }

    std::int64_t cppLarge(std::int32_t a, Large v, std::int32_t b)
    {
        return v.a + v.b * 10 + v.c * std::int64_t{100} + a - b;
    }

    Large cppMakeLarge(std::int64_t n)
    {
        return {n, n + 1, static_cast<std::uint8_t>(n + 2)};
    }

    std::int64_t cppNested(Nested v)
    {
        return cppPair(v.pair, 0) + cppFloats(v.floats, 0, v.floats);
    }

    Nested cppMakeNested(std::int64_t n)
    {
        return {cppMakePair(n), cppMakeFloats(n)};
    }

    std::int64_t cppFlags(Flags v)
    {
        return (v.first ? 100 : 0) + (v.second ? 1000 : 0) + v.number;
    }

    Flags cppMakeFlags(std::int64_t n)
    {
        return {n % 2 == 1, n % 2 == 0, static_cast<std::int8_t>(-n)};
    }

    std::int64_t cppEither(Either v)
    {
        return v.bits;
    }

    Either cppMakeEither(std::int64_t n)
    {
        return {.bits = n * 5};
    }

    std::int64_t cppTight(Tight v)
    {
        return v.kind * std::int64_t{1000} + v.value;
    }

    Tight cppMakeTight(std::int64_t n)
    {
        return {static_cast<std::uint8_t>(n), static_cast<std::int32_t>(-n)};
    }

    std::int64_t cppSingle(Single v)
    {
        return whole(v.value * 2);
    }

    Single cppMakeSingle(std::int64_t n)
    {
        return {static_cast<double>(n) + 0.5};
    }

    std::int64_t cppCrowded(std::int64_t a, Padded b, std::int64_t c, Doubles d, std::int64_t e,
                            Padded f, std::int64_t g, Mixed h)
    {
        return a + cppPadded(b) * 2 + c * 3 + cppDoubles(d, d) * 4 + e * 5 + cppPadded(f) * 6 +
               g * 7 + cppMixed(h) * 8;
    }

    std::int64_t hilPair(Pair v, std::int64_t n);
    Pair hilMakePair(std::int64_t n);
    std::int64_t hilBytes(std::int64_t n, Bytes v);
    Bytes hilMakeBytes(std::int64_t n);
    std::int64_t hilFloats(Floats v, float n, Floats w);
    Floats hilMakeFloats(std::int64_t n);
    std::int64_t hilDoubles(Doubles v, Doubles w);
    Doubles hilMakeDoubles(std::int64_t n);
    std::int64_t hilMixed(Mixed v);
    Mixed hilMakeMixed(std::int64_t n);
    std::int64_t hilLate(Late v);
    Late hilMakeLate(std::int64_t n);
    std::int64_t hilPadded(Padded v);
    Padded hilMakePadded(std::int64_t n);
    std::int64_t hilPointers(Pointers v);
    std::int64_t hilLarge(std::int32_t a, Large v, std::int32_t b);
    Large hilMakeLarge(std::int64_t n);
    std::int64_t hilNested(Nested v);
    Nested hilMakeNested(std::int64_t n);
    std::int64_t hilFlags(Flags v);
    Flags hilMakeFlags(std::int64_t n);
    std::int64_t hilEither(Either v);
    Either hilMakeEither(std::int64_t n);
    std::int64_t hilTight(Tight v);
    Tight hilMakeTight(std::int64_t n);
    std::int64_t hilSingle(Single v);
    Single hilMakeSingle(std::int64_t n);
    std::int64_t hilCrowded(std::int64_t a, Padded b, std::int64_t c, Doubles d, std::int64_t e,
                            Padded f, std::int64_t g, Mixed h);
    std::int32_t hilCallsCpp(std::int64_t n);

} // extern "C"

namespace blitz::testing
{
namespace
{

const TestCase CppToHil("HIL interface: C++ calls HIL", [](Test& test)
{
    constexpr std::int64_t n = 7;
    test.expectEqual(hilPair(cppMakePair(n), 5), cppPair(hilMakePair(n), 5), "Pair");
    test.expectEqual(hilBytes(5, cppMakeBytes(n)), cppBytes(5, hilMakeBytes(n)), "Bytes");
    test.expectEqual(hilFloats(cppMakeFloats(n), 3, cppMakeFloats(n)),
                     cppFloats(hilMakeFloats(n), 3, hilMakeFloats(n)), "Floats");
    test.expectEqual(hilDoubles(cppMakeDoubles(n), cppMakeDoubles(n)),
                     cppDoubles(hilMakeDoubles(n), hilMakeDoubles(n)), "Doubles");
    test.expectEqual(hilMixed(cppMakeMixed(n)), cppMixed(hilMakeMixed(n)), "Mixed");
    test.expectEqual(hilLate(cppMakeLate(n)), cppLate(hilMakeLate(n)), "Late");
    test.expectEqual(hilPadded(cppMakePadded(n)), cppPadded(hilMakePadded(n)), "Padded");
    test.expectEqual(hilLarge(9, cppMakeLarge(n), 4), cppLarge(9, hilMakeLarge(n), 4), "Large");
    test.expectEqual(hilNested(cppMakeNested(n)), cppNested(hilMakeNested(n)), "Nested");
    test.expectEqual(hilFlags(cppMakeFlags(n)), cppFlags(hilMakeFlags(n)), "Flags");
    test.expectEqual(hilEither(cppMakeEither(n)), cppEither(hilMakeEither(n)), "Either");
    test.expectEqual(hilTight(cppMakeTight(n)), cppTight(hilMakeTight(n)), "Tight");
    test.expectEqual(hilSingle(cppMakeSingle(n)), cppSingle(hilMakeSingle(n)), "Single");
    Pair pair = {.a = 1, .b = 2};
    test.expectEqual(hilPointers({.text = "B", .pair = &pair}), 68);
    test.expectEqual(hilPointers({.text = "B", .pair = nullptr}), 66);
    const Padded padded = cppMakePadded(n);
    const Doubles doubles = cppMakeDoubles(n);
    const Mixed mixed = cppMakeMixed(n);
    test.expectEqual(hilCrowded(1, padded, 2, doubles, 3, padded, 4, mixed),
                     cppCrowded(1, padded, 2, doubles, 3, padded, 4, mixed));
});

const TestCase HilToCpp("HIL interface: HIL calls C++",
                        [](Test& test) { test.expectEqual(hilCallsCpp(7), 0); });

} // namespace
} // namespace blitz::testing
