// Compares software floating point with the arithmetic of the machine running the tests.

#include "blitz/base/floatValue.hpp"
#include "support/test.hpp"

#include <array>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

#if defined(__x86_64__) && defined(__linux__)
#define BLITZ_TEST_X86_FLOATS 1 // The host also has the f80 and f128 formats.
#endif

namespace blitz::testing
{
namespace
{

constexpr FloatKind AllKinds[] = {FloatKind::BF16, FloatKind::F16, FloatKind::F32,
                                  FloatKind::F64,  FloatKind::F80, FloatKind::F128};
constexpr RoundingMode AllRoundingModes[] = {RoundingMode::NearestEven, RoundingMode::NearestAway,
                                             RoundingMode::TowardZero, RoundingMode::Down,
                                             RoundingMode::Up};

struct HostMode
{
    RoundingMode rounding;
    int host;
};

constexpr HostMode HostModes[] = {{RoundingMode::NearestEven, FE_TONEAREST},
                                  {RoundingMode::TowardZero, FE_TOWARDZERO},
                                  {RoundingMode::Down, FE_DOWNWARD},
                                  {RoundingMode::Up, FE_UPWARD}};

// Prefers the values where rounding and special cases go wrong.
FloatValue randomFloat(Random& random, FloatKind kind)
{
    const FloatFormat& format = floatFormat(kind);
    const bool negative = random.flip();
    switch (random.below(24))
    {
    case 0:
        return FloatValue::zero(kind, negative);
    case 1:
        return FloatValue::infinity(kind, negative);
    case 2:
        return FloatValue::quietNan(kind);
    case 3:
        return FloatValue::largest(kind, negative);
    case 4:
        return FloatValue::smallestNormal(kind).withSign(negative);
    case 5:
        return FloatValue::smallestSubnormal(kind).withSign(negative);
    default:
        break;
    }
    // Significands with few set bits often land exactly between two results.
    const std::uint32_t precision = format.precision;
    WideInt significand(precision, std::array<std::uint64_t, 2>{random.next(), random.next()});
    if (random.below(3) == 0)
    {
        const auto cut = static_cast<std::uint32_t>(random.below(precision));
        significand = significand.shiftRight(cut, Signedness::Unsigned).shiftLeft(cut);
    }
    const std::uint32_t exponentRange = 1U << format.exponentBits;
    // Half of the exponents are near one, so that additions overlap.
    const std::uint32_t exponent =
        random.flip() ? static_cast<std::uint32_t>(random.below(exponentRange - 1))
                      : exponentRange / 2 - 1 - precision +
                            static_cast<std::uint32_t>(random.below(precision * std::uint64_t{2})) %
                                (exponentRange / 2);
    const std::uint32_t stored = format.explicitLeadingBit ? precision : precision - 1;
    if (format.explicitLeadingBit)
    { // Only build encodings that the processor accepts.
        const WideInt leading = WideInt::smallest(precision, Signedness::Signed);
        significand = exponent == 0 ? significand & ~leading : significand | leading;
    }
    WideInt bits = significand.truncate(stored).extend(format.bits, Signedness::Unsigned);
    bits |= WideInt(format.bits, exponent & (exponentRange - 1)).shiftLeft(stored);
    return FloatValue::fromBits(kind, bits).withSign(negative);
}

// Sets the processor's rounding mode for one scope and clears its exception flags.
class HostRounding
{
public:
    explicit HostRounding(int mode) : previous(std::fegetround())
    {
        std::fesetround(mode);
        std::feclearexcept(FE_ALL_EXCEPT);
    }

    HostRounding(const HostRounding&) = delete;
    HostRounding& operator=(const HostRounding&) = delete;

    ~HostRounding() { std::fesetround(previous); }

    [[nodiscard]] static FloatFlags flags()
    {
        return {.invalid = std::fetestexcept(FE_INVALID) != 0,
                .divideByZero = std::fetestexcept(FE_DIVBYZERO) != 0,
                .overflow = std::fetestexcept(FE_OVERFLOW) != 0,
                .underflow = std::fetestexcept(FE_UNDERFLOW) != 0,
                .inexact = std::fetestexcept(FE_INEXACT) != 0};
    }

private:
    int previous;
};

template <typename T>
struct Host;

template <>
struct Host<float>
{
    static constexpr FloatKind kind = FloatKind::F32;

    static float multiplyAdd(float a, float b, float c) { return std::fma(a, b, c); }

    static float squareRoot(float a) { return std::sqrt(a); }

    static float remainder(float a, float b) { return std::fmod(a, b); }

    static float toIntegral(float a) { return std::rint(a); }
};

template <>
struct Host<double>
{
    static constexpr FloatKind kind = FloatKind::F64;

    static double multiplyAdd(double a, double b, double c) { return std::fma(a, b, c); }

    static double squareRoot(double a) { return std::sqrt(a); }

    static double remainder(double a, double b) { return std::fmod(a, b); }

    static double toIntegral(double a) { return std::rint(a); }
};

#ifdef BLITZ_TEST_X86_FLOATS
template <>
struct Host<long double>
{
    static constexpr FloatKind kind = FloatKind::F80;

    static long double multiplyAdd(long double a, long double b, long double c)
    {
        return std::fma(a, b, c);
    }

    static long double squareRoot(long double a) { return std::sqrt(a); }

    static long double remainder(long double a, long double b) { return std::fmod(a, b); }

    static long double toIntegral(long double a) { return std::rint(a); }
};

__extension__ using Quad = __float128;

template <>
struct Host<Quad>
{
    static constexpr FloatKind kind = FloatKind::F128;

    static Quad multiplyAdd(Quad a, Quad b, Quad c) { return __builtin_fmaf128(a, b, c); }

    static Quad squareRoot(Quad a) { return __builtin_sqrtf128(a); }

    static Quad remainder(Quad a, Quad b) { return __builtin_fmodf128(a, b); }

    static Quad toIntegral(Quad a) { return __builtin_rintf128(a); }
};
#endif

template <typename T>
T toHost(const FloatValue& value)
{
    const WideInt bits = value.toBits();
    T result = 0;
    std::memcpy(&result, bits.asWords().data(), value.format().bits / 8U);
    return result;
}

template <typename T>
FloatValue fromHost(T value)
{
    const std::uint32_t bits = floatFormat(Host<T>::kind).bits;
    std::array<std::uint64_t, 2> storage = {};
    std::memcpy(storage.data(), &value, bits / 8U);
    return FloatValue::fromBits(Host<T>::kind, WideInt(bits, storage));
}

std::string show(const FloatValue& value)
{
    return value.toBits().toString(Signedness::Unsigned, 16);
}

bool sameNumber(const FloatValue& left, const FloatValue& right)
{
    return left == right || (left.isNan() && right.isNan());
}

template <typename T>
void compareWithHost(Test& test, std::uint64_t seed, int rounds)
{
    constexpr FloatKind kind = Host<T>::kind;
    Random random(seed);
    for (int round = 0; round < rounds; ++round)
    {
        const FloatValue a = randomFloat(random, kind);
        const FloatValue b = randomFloat(random, kind);
        const FloatValue c = randomFloat(random, kind);
        // Volatile keeps the compiler from computing with another rounding mode.
        volatile T hostA = toHost<T>(a);
        volatile T hostB = toHost<T>(b);
        volatile T hostC = toHost<T>(c);
        for (const auto& [rounding, hostMode] : HostModes)
        {
            const auto compare =
                [&](std::string_view name, const FloatResult& actual, auto&& compute)
            {
                FloatValue expected(kind);
                FloatFlags flags;
                {
                    const HostRounding mode(hostMode);
                    volatile T result = compute();
                    flags = HostRounding::flags();
                    expected = fromHost<T>(result);
                }
                test.expect(sameNumber(actual.value, expected),
                            std::format("{} {} {} {}: got {}, expected {}", name, show(a), show(b),
                                        show(c), show(actual.value), show(expected)));
                // Processors differ on whether a result that rounds up to the smallest normal
                // number underflows.
                if (expected.absolute() == FloatValue::smallestNormal(kind))
                {
                    flags.underflow = actual.flags.underflow;
                }
                // They also differ on zero times infinity plus NaN.
                if (name == "multiply-add" && c.isNan())
                {
                    flags.invalid = actual.flags.invalid;
                }
                test.expect(actual.flags == flags,
                            std::format("{} flags for {} {} {}", name, show(a), show(b), show(c)));
            };
            compare("add", a.add(b, rounding), [&]() -> T { return hostA + hostB; });
            compare("subtract", a.subtract(b, rounding), [&]() -> T { return hostA - hostB; });
            compare("multiply", a.multiply(b, rounding), [&]() -> T { return hostA * hostB; });
            compare("divide", a.divide(b, rounding), [&]() -> T { return hostA / hostB; });
            compare("square root", a.squareRoot(rounding),
                    [&]() -> T { return Host<T>::squareRoot(hostA); });
            compare("round", a.roundToIntegral(rounding),
                    [&]() -> T { return Host<T>::toIntegral(hostA); });
            compare("multiply-add", a.multiplyAdd(b, c, rounding),
                    [&]() -> T { return Host<T>::multiplyAdd(hostA, hostB, hostC); });

            const auto integer = static_cast<std::int64_t>(random.next() >> random.below(64));
            volatile std::int64_t hostInteger = integer;
            compare("from integer",
                    FloatValue::fromInt(kind, WideInt::fromSigned(64, integer), Signedness::Signed,
                                        rounding),
                    [&]() -> T { return static_cast<T>(hostInteger); });
        }
        test.expect(sameNumber(a.remainder(b).value, fromHost<T>(Host<T>::remainder(hostA, hostB))),
                    std::format("remainder {} {}", show(a), show(b)));
        test.expect((a.compare(b) < 0) == (hostA < hostB), "less than");
        test.expect((a.compare(b) == 0) == (hostA == hostB), "equal");
        test.expect((a.compare(b) > 0) == (hostA > hostB), "greater than");

        const FloatToIntResult integer = a.toInt(64, Signedness::Signed);
        if (!integer.flags.invalid)
        {
            test.expectEqual(integer.value.toSigned().value_or(0), static_cast<std::int64_t>(hostA),
                             "to integer");
        }
        else
        {
            const T limit = static_cast<T>(9223372036854775808.0);
            test.expect(!(hostA > -limit && hostA < limit), "to integer rejects a valid number");
        }
    }
}

const TestCase F32("FloatValue: f32 matches the processor",
                   [](Test& test) { compareWithHost<float>(test, 10, 3000); });
const TestCase F64("FloatValue: f64 matches the processor",
                   [](Test& test) { compareWithHost<double>(test, 11, 3000); });
#ifdef BLITZ_TEST_X86_FLOATS
const TestCase F80("FloatValue: f80 matches the processor",
                   [](Test& test) { compareWithHost<long double>(test, 12, 3000); });
const TestCase F128("FloatValue: f128 matches the C library",
                    [](Test& test) { compareWithHost<Quad>(test, 13, 3000); });
#endif

// An f64 has more than twice the precision of the small formats, so computing in f64 and then
// rounding again gives the correctly rounded small result.
const TestCase SmallFormats("FloatValue: f16 and bf16 match f64 rounded down", [](Test& test)
{
    Random random(14);
    for (const FloatKind kind : {FloatKind::F16, FloatKind::BF16})
    {
        for (int round = 0; round < 10000; ++round)
        {
            const FloatValue a = randomFloat(random, kind);
            const FloatValue b = randomFloat(random, kind);
            const FloatValue wideA = a.convert(FloatKind::F64).value;
            const FloatValue wideB = b.convert(FloatKind::F64).value;
            test.expect(sameNumber(wideA.convert(kind).value, a), "widening must be exact");
            const auto compare =
                [&](std::string_view name, const FloatResult& actual, const FloatResult& wide)
            {
                test.expect(sameNumber(actual.value, wide.value.convert(kind).value),
                            std::format("{} {} {}", name, show(a), show(b)));
            };
            compare("add", a.add(b), wideA.add(wideB));
            compare("multiply", a.multiply(b), wideA.multiply(wideB));
            compare("divide", a.divide(b), wideA.divide(wideB));
            compare("square root", a.squareRoot(), wideA.squareRoot());
        }
    }
});

const TestCase Conversions("FloatValue: conversions match the processor", [](Test& test)
{
    Random random(15);
    for (int round = 0; round < 10000; ++round)
    {
        const FloatValue wide = randomFloat(random, FloatKind::F64);
        for (const auto& [rounding, hostMode] : HostModes)
        {
            volatile double host = toHost<double>(wide);
            FloatValue expected(FloatKind::F32);
            {
                const HostRounding mode(hostMode);
                volatile float narrow = static_cast<float>(host);
                expected = fromHost<float>(narrow);
            }
            test.expect(sameNumber(wide.convert(FloatKind::F32, rounding).value, expected),
                        show(wide));
        }
        // Every value survives a trip through a larger format.
        for (const FloatKind kind : AllKinds)
        {
            const FloatValue value = randomFloat(random, kind);
            for (const FloatKind larger : AllKinds)
            {
                const FloatFormat& from = floatFormat(kind);
                const FloatFormat& to = floatFormat(larger);
                if (to.precision >= from.precision && to.exponentBits >= from.exponentBits)
                {
                    const FloatResult widened = value.convert(larger);
                    test.expect(!widened.flags.any(), "widening must be exact");
                    test.expect(widened.value.convert(kind).value == value, show(value));
                }
            }
        }
    }
});

const TestCase RoundingAway("FloatValue: rounds ties away from zero on request", [](Test& test)
{
    const auto rounded = [](double value, RoundingMode mode)
    { return FloatValue::fromHost(value).roundToIntegral(mode).value.toHostDouble(); };
    test.expectEqual(rounded(2.5, RoundingMode::NearestAway), 3.0);
    test.expectEqual(rounded(-2.5, RoundingMode::NearestAway), -3.0);
    test.expectEqual(rounded(2.5, RoundingMode::NearestEven), 2.0);
    test.expectEqual(rounded(0.49999999999999994, RoundingMode::NearestAway), 0.0);
});

const TestCase Limits("FloatValue: special values have the right bits", [](Test& test)
{
    test.expect(FloatValue::largest(FloatKind::F64) ==
                FloatValue::fromHost(std::numeric_limits<double>::max()));
    test.expect(FloatValue::smallestNormal(FloatKind::F32) ==
                FloatValue::fromHost(std::numeric_limits<float>::min()));
    test.expect(FloatValue::smallestSubnormal(FloatKind::F64) ==
                FloatValue::fromHost(std::numeric_limits<double>::denorm_min()));
    test.expectEqual(show(FloatValue::infinity(FloatKind::F80)), "7fff8000000000000000");
    test.expectEqual(show(FloatValue::quietNan(FloatKind::F80)), "7fffc000000000000000");
    test.expectEqual(show(FloatValue::quietNan(FloatKind::BF16)), "7fc0");
    for (const FloatKind kind : AllKinds)
    {
        test.expect(FloatValue::smallestSubnormal(kind).isSubnormal());
        test.expect(!FloatValue::smallestNormal(kind).isSubnormal());
        test.expect(FloatValue::largest(kind).isFinite());
        test.expect(FloatValue::quietNan(kind).isNan());
        test.expect(!FloatValue::quietNan(kind).isSignalingNan());
    }
});

const TestCase MinimumMaximum("FloatValue: minimum and maximum families", [](Test& test)
{
    const FloatValue one = FloatValue::fromHost(1.0);
    const FloatValue nan = FloatValue::quietNan(FloatKind::F64);
    const FloatValue zero = FloatValue::zero(FloatKind::F64);
    const FloatValue minusZero = FloatValue::zero(FloatKind::F64, true);
    test.expect(one.minimum(nan).value.isNan());
    test.expect(one.minimumNumber(nan).value == one);
    test.expect(nan.maximumNumber(one).value == one);
    test.expect(zero.minimum(minusZero).value == minusZero);
    test.expect(minusZero.maximum(zero).value == zero);
    test.expect(one.maximum(zero).value == one);
    test.expect(one.minimum(zero).value == zero);
});

const TestCase WideIntegers("FloatValue: converts very wide integers", [](Test& test)
{
    for (const RoundingMode rounding : AllRoundingModes)
    {
        const WideInt power = WideInt::one(5000).shiftLeft(4999);
        const FloatResult result =
            FloatValue::fromInt(FloatKind::F128, power, Signedness::Unsigned, rounding);
        test.expect(!result.flags.any());
        test.expectEqual(result.value.toInt(5000, Signedness::Unsigned).value, power);
        test.expect(result.value.toInt(4999, Signedness::Unsigned).flags.invalid);
    }
    // One lost bit far below must still break the tie upward.
    const WideInt tie = WideInt::one(1000).shiftLeft(900) | WideInt::one(1000).shiftLeft(847);
    const auto convert = [](const WideInt& value)
    {
        return FloatValue::fromInt(FloatKind::F64, value, Signedness::Unsigned)
            .value.toHostDouble();
    };
    test.expectEqual(convert(tie), std::ldexp(1.0, 900));
    test.expectEqual(convert(tie | WideInt::one(1000)),
                     std::nextafter(std::ldexp(1.0, 900), INFINITY));
});

} // namespace
} // namespace blitz::testing
