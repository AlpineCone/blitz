#include "blitz/base/wideInt.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <bit>
#include <string>

namespace blitz::testing
{
namespace
{

constexpr Signedness BothSigns[] = {Signedness::Unsigned, Signedness::Signed};

// Mixes ordinary random bits with long runs of zeros and ones, where carries go wrong.
WideInt randomInt(Random& random, std::uint32_t width)
{
    SmallVector<std::uint64_t, 8> bits;
    for (std::uint32_t index = 0; index <= width / 64; ++index)
    {
        const std::uint64_t choice = random.below(4);
        bits.push(choice == 0 ? 0 : choice == 1 ? ~std::uint64_t{0} : random.next());
    }
    WideInt value(width, bits);
    return random.below(3) == 0 ? value.shiftRight(static_cast<std::uint32_t>(random.below(width)),
                                                   Signedness::Unsigned)
                                : value;
}

// Computes the exact mathematical value for small widths.
std::int64_t exact(std::uint64_t bits, unsigned width, Signedness signedness)
{
    const bool negative = signedness == Signedness::Signed && ((bits >> (width - 1)) & 1) != 0;
    return static_cast<std::int64_t>(bits) - (negative ? std::int64_t{1} << width : 0);
}

const TestCase Exhaustive("WideInt: every pair of small values", [](Test& test)
{
    for (unsigned width = 1; width <= 6; ++width)
    {
        const std::uint64_t count = std::uint64_t{1} << width;
        for (std::uint64_t leftBits = 0; leftBits < count; ++leftBits)
        {
            for (std::uint64_t rightBits = 0; rightBits < count; ++rightBits)
            {
                const WideInt left(width, leftBits);
                const WideInt right(width, rightBits);
                for (const Signedness sign : BothSigns)
                {
                    const std::int64_t a = exact(leftBits, width, sign);
                    const std::int64_t b = exact(rightBits, width, sign);
                    const std::int64_t low =
                        sign == Signedness::Signed ? -(std::int64_t{1} << (width - 1)) : 0;
                    const std::int64_t high = low + static_cast<std::int64_t>(count) - 1;

                    const auto checkOperation = [&](std::int64_t wanted,
                                                    const WideInt::Overflowing& wrapped,
                                                    const WideInt& saturated)
                    {
                        test.expectEqual(wrapped.value, WideInt::fromSigned(width, wanted));
                        test.expectEqual(wrapped.overflowed, wanted < low || wanted > high);
                        test.expectEqual(saturated,
                                         WideInt::fromSigned(width, std::clamp(wanted, low, high)));
                    };
                    checkOperation(a + b, left.addOverflowing(right, sign),
                                   left.addSaturating(right, sign));
                    checkOperation(a - b, left.subtractOverflowing(right, sign),
                                   left.subtractSaturating(right, sign));
                    checkOperation(a * b, left.multiplyOverflowing(right, sign),
                                   left.multiplySaturating(right, sign));
                    test.expectEqual(left.multiplyHigh(right, sign),
                                     WideInt::fromSigned(width, (a * b) >> width));
                    test.expect(left.compare(right, sign) == (a <=> b));
                    if (b != 0)
                    {
                        const auto [quotient, remainder] = left.divide(right, sign);
                        test.expectEqual(quotient, WideInt::fromSigned(width, a / b));
                        test.expectEqual(remainder, WideInt::fromSigned(width, a % b));
                    }
                    const auto amount = static_cast<std::uint32_t>(rightBits);
                    test.expectEqual(left.shiftRight(amount, sign),
                                     WideInt::fromSigned(width, a >> amount));
                    test.expectEqual(left.shiftLeft(amount),
                                     WideInt(width, amount < 64 ? leftBits << amount : 0));
                }
            }
        }
    }
});

const TestCase Algebra("WideInt: algebra holds at any width", [](Test& test)
{
    Random random(4);
    for (int round = 0; round < 6000; ++round)
    {
        const auto width = static_cast<std::uint32_t>(round % 50 == 0 ? 1 + random.below(5000)
                                                                      : 1 + random.below(400));
        const WideInt a = randomInt(random, width);
        const WideInt b = randomInt(random, width);
        const WideInt c = randomInt(random, width);
        test.expectEqual((a + b) - b, a);
        test.expectEqual((a + b) * c, a * c + b * c);
        test.expectEqual((a ^ b) + (a & b) + (a & b), a + b);
        test.expectEqual(~a + WideInt::one(width), -a);

        for (const Signedness sign : BothSigns)
        {
            if (!b.isZero())
            {
                const auto [quotient, remainder] = a.divide(b, sign);
                test.expectEqual(quotient * b + remainder, a, "division identity");
                test.expect(remainder.absolute().compare(b.absolute(), Signedness::Unsigned) < 0 ||
                                sign == Signedness::Unsigned,
                            "remainder too large");
                if (sign == Signedness::Unsigned)
                {
                    test.expect(remainder.compare(b, sign) < 0, "remainder too large");
                }
            }
            // The two product halves form the exact product.
            const std::uint32_t twice = width * 2;
            const WideInt product = a.extend(twice, sign) * b.extend(twice, sign);
            test.expectEqual(product.truncate(width), a * b);
            test.expectEqual(product.shiftRight(width, sign).truncate(width),
                             a.multiplyHigh(b, sign));
            test.expectEqual(a.multiplyOverflowing(b, sign).overflowed,
                             (a * b).extend(twice, sign) != product);
            const std::uint32_t wider = width + 1;
            test.expectEqual(a.addOverflowing(b, sign).overflowed,
                             (a + b).extend(wider, sign) !=
                                 a.extend(wider, sign) + b.extend(wider, sign));

            for (const unsigned base : {2U, 8U, 10U, 16U})
            {
                const auto parsed = WideInt::parse(a.toString(sign, base), width, sign, base);
                test.expect(parsed && *parsed == a, "text round trip");
            }
        }

        const auto amount = static_cast<std::uint32_t>(random.below(std::uint64_t{width} * 2));
        test.expectEqual(a.rotateLeft(amount).rotateRight(amount), a);
        test.expectEqual(a.rotateLeft(1).countOnes(), a.countOnes());
        test.expectEqual(a.reverseBits().reverseBits(), a);
        test.expectEqual(a.reverseBits().countTrailingZeros(), a.countLeadingZeros());
        if (width % 8 == 0)
        {
            test.expectEqual(a.reverseBytes().reverseBytes(), a);
            test.expectEqual(a.reverseBytes().truncate(8),
                             a.shiftRight(width - 8, Signedness::Unsigned).truncate(8));
        }
    }
});

const TestCase Parsing("WideInt: reads and rejects text", [](Test& test)
{
    const auto parse = [](std::string_view text, std::uint32_t width, Signedness sign,
                          unsigned base = 10) { return WideInt::parse(text, width, sign, base); };
    test.expect(parse("-128", 8, Signedness::Signed) == WideInt(8, 0x80));
    test.expect(parse("1_000", 16, Signedness::Unsigned) == WideInt(16, 1000));
    test.expect(parse("fF", 8, Signedness::Unsigned, 16) == WideInt(8, 255));
    test.expect(!parse("128", 8, Signedness::Signed));
    test.expect(!parse("-129", 8, Signedness::Signed));
    test.expect(!parse("256", 8, Signedness::Unsigned));
    test.expect(!parse("18446744073709551616", 64, Signedness::Unsigned));
    test.expect(!parse("-1", 8, Signedness::Unsigned));
    for (const std::string_view text : {"", "-", "_1", "1_", "12a", "+1", " 1"})
    {
        test.expect(!parse(text, 32, Signedness::Signed), text);
    }
    test.expectEqual(WideInt::allOnes(128).toString(Signedness::Unsigned),
                     "340282366920938463463374607431768211455");
    test.expectEqual(WideInt::allOnes(MaxIntBits).toString(Signedness::Signed), "-1");
});

const TestCase Queries("WideInt: answers questions about its bits", [](Test& test)
{
    const WideInt minusOne = WideInt::allOnes(100);
    test.expectEqual(minusOne.toSigned().value_or(0), -1);
    test.expect(!minusOne.toUnsigned());
    test.expectEqual(minusOne.signedBits(), 1U);
    test.expectEqual(WideInt(100, 5).signedBits(), 4U);
    test.expectEqual(WideInt::zero(100).countTrailingZeros(), 100U);
    test.expect(WideInt(100, 1024).isPowerOfTwo());
    test.expect(!WideInt::zero(100).isPowerOfTwo());
});

} // namespace
} // namespace blitz::testing
