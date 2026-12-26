#include "blitz/base/floatValue.hpp"
#include "support/test.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <format>
#include <string>

namespace blitz::testing
{
namespace
{

constexpr FloatKind AllKinds[] = {FloatKind::BF16, FloatKind::F16, FloatKind::F32,
                                  FloatKind::F64,  FloatKind::F80, FloatKind::F128};

FloatValue parsed(std::string_view text, FloatKind kind)
{
    return FloatValue::parse(text, kind).value().value;
}

// Only finite values with valid encodings.
FloatValue randomFinite(Random& random, FloatKind kind)
{
    for (;;)
    {
        const WideInt bits(floatFormat(kind).bits,
                           std::array<std::uint64_t, 2>{random.next(), random.next()});
        const FloatValue value = FloatValue::fromBits(kind, bits);
        if (value.isFinite())
        {
            return value;
        }
    }
}

const TestCase RoundTrip("Float text: every number reads back unchanged", [](Test& test)
{
    Random random(20);
    for (const FloatKind kind : AllKinds)
    {
        const bool isLarge = floatFormat(kind).exponentBits > 11;
        for (int round = 0; round < (isLarge ? 300 : 5000); ++round)
        {
            const FloatValue value = randomFinite(random, kind);
            const std::string text = value.toString();
            test.expect(parsed(text, kind) == value, text);
            const std::string hex = value.toHexString();
            test.expect(parsed(hex, kind) == value, hex);
        }
        for (const FloatValue& value :
             {FloatValue::zero(kind, true), FloatValue::largest(kind),
              FloatValue::smallestNormal(kind), FloatValue::smallestSubnormal(kind),
              FloatValue::infinity(kind, true)})
        {
            test.expect(parsed(value.toString(), kind) == value, value.toString());
            test.expect(parsed(value.toHexString(), kind) == value, value.toHexString());
        }
    }
});

const TestCase EveryF16("Float text: every f16 and bf16 reads back unchanged", [](Test& test)
{
    for (const FloatKind kind : {FloatKind::F16, FloatKind::BF16})
    {
        for (std::uint32_t bits = 0; bits < 65536; ++bits)
        {
            const FloatValue value = FloatValue::fromBits(kind, WideInt(16, bits));
            if (value.isFinite())
            {
                test.expect(parsed(value.toString(), kind) == value, value.toString());
            }
        }
    }
});

// The digits of a number without its sign, point, exponent and outer zeros.
std::string significantDigits(std::string_view text)
{
    std::string digits;
    for (const char character : text.substr(0, text.find('e')))
    {
        if (character >= '0' && character <= '9' && !(digits.empty() && character == '0'))
        {
            digits += character;
        }
    }
    digits.erase(digits.find_last_not_of('0') + 1);
    return digits;
}

const TestCase Shortest("Float text: prints the shortest digits", [](Test& test)
{
    Random random(21);
    const auto compare = [&](auto hostValue)
    {
        std::array<char, 64> buffer;
        const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), hostValue,
                                       std::chars_format::scientific)
                             .ptr;
        const std::string_view expected(buffer.data(), end);
        const std::string actual = FloatValue::fromHost(hostValue).toString();
        test.expectEqual(significantDigits(actual), significantDigits(expected), actual);
    };
    for (int round = 0; round < 5000; ++round)
    {
        compare(randomFinite(random, FloatKind::F64).toHostDouble());
        compare(static_cast<float>(randomFinite(random, FloatKind::F32).toHostDouble()));
        compare(std::ldexp(1.0, static_cast<int>(random.below(2000)) - 1000)); // Uneven gaps.
    }
});

const TestCase MatchesLibrary("Float text: reads decimals like the C library", [](Test& test)
{
    Random random(22);
    for (int round = 0; round < 5000; ++round)
    {
        std::string text = random.flip() ? "-" : "";
        const std::size_t digits = 1 + random.below(30);
        const std::size_t point = random.below(digits + 1);
        for (std::size_t index = 0; index < digits; ++index)
        {
            if (index == point)
            {
                text += '.';
            }
            text += static_cast<char>('0' + random.below(10));
        }
        const int range = round % 2 == 0 ? 30 : 340;
        text += std::format(
            "e{}", static_cast<int>(random.below(static_cast<std::uint64_t>(range) * 2)) - range);
        test.expect(parsed(text, FloatKind::F64) ==
                        FloatValue::fromHost(std::strtod(text.c_str(), nullptr)),
                    text);
        test.expect(parsed(text, FloatKind::F32) ==
                        FloatValue::fromHost(std::strtof(text.c_str(), nullptr)),
                    text);
    }
});

const TestCase HardCases("Float text: rounds long decimals correctly", [](Test& test)
{
    // 1 + 2^-53 lies exactly between two f64 numbers. A digit far away decides.
    const std::string tie = "1.00000000000000011102230246251565404236316680908203125";
    test.expectEqual(parsed(tie, FloatKind::F64).toHostDouble(), 1.0);
    test.expectEqual(parsed(tie + "0000000001", FloatKind::F64).toHostDouble(), 1.0000000000000002);
    test.expectEqual(parsed(tie + std::string(20000, '0') + "1", FloatKind::F64).toHostDouble(),
                     1.0000000000000002);
    // The same tie in hexadecimal.
    test.expectEqual(parsed("0x1.00000000000008p0", FloatKind::F64).toHostDouble(), 1.0);
    test.expectEqual(parsed("0x1.000000000000080000000001p0", FloatKind::F64).toHostDouble(),
                     1.0000000000000002);

    test.expect(parsed("1e999999999999999999999", FloatKind::F128).isInfinity());
    test.expect(parsed("-1e-999999999999999999999", FloatKind::F128) ==
                FloatValue::zero(FloatKind::F128, true));
    test.expect(parsed("0x1p99999999999", FloatKind::F80).isInfinity());
    test.expectEqual(parsed("1" + std::string(400, '0') + "e-400", FloatKind::F64).toHostDouble(),
                     1.0);
    const auto up = FloatValue::parse("1e-400", FloatKind::F64, RoundingMode::Up);
    test.expect(up->value == FloatValue::smallestSubnormal(FloatKind::F64));
    test.expect(up->flags.underflow && up->flags.inexact);
});

const TestCase Format("Float text: is easy to read", [](Test& test)
{
    const auto shown = [](double value) { return FloatValue::fromHost(value).toString(); };
    test.expectEqual(shown(1), "1.0");
    test.expectEqual(shown(0.1), "0.1");
    test.expectEqual(shown(-1234.5), "-1234.5");
    test.expectEqual(shown(0.00012), "0.00012");
    test.expectEqual(shown(1e-7), "1e-7");
    test.expectEqual(shown(1.5e300), "1.5e300");
    test.expectEqual(shown(5e-324), "5e-324");
    test.expectEqual(shown(9007199254740993.0), "9007199254740992.0");
    test.expectEqual(FloatValue::fromHost(1.5).toHexString(), "0x1.8p0");
    test.expectEqual(FloatValue::fromHost(0.1F).toHexString(), "0x1.99999ap-4");
});

const TestCase Rejects("Float text: rejects malformed numbers", [](Test& test)
{
    for (const std::string_view text :
         {"", "-", ".", "e5", "1e", "1e+", "1.2.3", "0x", "0x.p1", "0x1p", "1f", "--1", " 1", "in"})
    {
        test.expect(!FloatValue::parse(text, FloatKind::F64), text);
    }
    test.expect(FloatValue::parse(".5", FloatKind::F64).has_value());
    test.expect(FloatValue::parse("5.", FloatKind::F64).has_value());
    test.expect(FloatValue::parse("-INF", FloatKind::F64)->value.isInfinity());
});

} // namespace
} // namespace blitz::testing
