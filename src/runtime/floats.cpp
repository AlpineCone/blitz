#include "runtime/library.hpp"

namespace blitz
{

// In two pieces, because Visual Studio allows only 16 KB in each.
const std::string_view FloatLibrary = R"(
// Floats of all formats, as bits at the bottom of a `u128`. Results are rounded to the nearest
// value, and to the even one if two are equally near.

struct Format {
    u32 width;
    i32 precision;       // Significant bits, including the leading one.
    i32 largestExponent;
    bool hasLeadingBit;  // Only the x87 format stores it.
}

// In the order of FloatKind.
const [6]Format formats = {
    {16, 8, 127, false},
    {16, 11, 15, false},
    {32, 24, 127, false},
    {64, 53, 1023, false},
    {80, 64, 16383, true},
    {128, 113, 16383, false},
};

enum Kind : u8 { zero, finite, infinity, nan }

// A finite number is mantissa / 2^127 * 2^exponent, and the first bit of the mantissa is set.
struct Number {
    u128 mantissa;
    i32 exponent;
    Kind kind;
    bool isNegative;
}

const u128 topBit = 1 << 127;

u32 fractionBits(*const Format format) {
    return format.hasLeadingBit ? 64 : (format.precision - 1) as u32;
}

u128 signBit(*const Format format, bool isNegative) {
    return (isNegative ? 1 : 0) << (format.width - 1);
}

u128 infinityBits(*const Format format, bool isNegative) {
    const u128 exponents = (format.largestExponent * 2 + 1) as u128;
    const u128 leading = format.hasLeadingBit ? 1 << 63 : 0;
    return signBit(format, isNegative) | exponents << fractionBits(format) | leading;
}

u128 nanBits(*const Format format) {
    return infinityBits(format, false) | 1 << (format.precision - 2) as u32;
}

Number unpack(*const Format format, u128 bits) {
    const u32 stored = fractionBits(format);
    const i32 field = @truncate(i32, bits >> stored) & (format.largestExponent * 2 + 1);
    u128 fraction = bits & ((1 << stored) - 1);
    Number number = {};
    number.isNegative = (bits >> (format.width - 1) & 1) != 0;
    const bool hasLeading = (fraction >> 63 & 1) != 0;
    if (format.hasLeadingBit && field != 0 && !hasLeading) {
        number.kind = .nan;
        return number;
    }
    if (field == format.largestExponent * 2 + 1) {
        const u128 payload = format.hasLeadingBit ? fraction ^ 1 << 63 : fraction;
        number.kind = payload == 0 ? .infinity : .nan;
        return number;
    }
    if (field != 0 && !format.hasLeadingBit) { fraction |= 1 << stored; }
    if (fraction == 0) { return number; }
    const u32 shift = @truncate(u32, @leadingZeros(fraction));
    number.kind = .finite;
    number.mantissa = fraction << shift;
    number.exponent = (field == 0 ? 1 : field) - format.largestExponent + 128 - format.precision -
                      (shift as i32);
    return number;
}

// Rounds a finite number. `hasMore` tells that the exact mantissa is a little larger.
u128 pack(*const Format format, bool isNegative, i32 exponent, u128 mantissa, bool hasMore) {
    const i32 smallest = 1 - format.largestExponent;
    if (exponent > format.largestExponent) { return infinityBits(format, isNegative); }
    i32 dropped = 128 - format.precision;
    if (exponent < smallest) { dropped += smallest - exponent; }
    const u128 sign = signBit(format, isNegative);
    if (dropped > 128) { return sign; }
    const u128 all = mantissa | (hasMore ? 1 : 0);
    u128 kept = dropped == 128 ? 0 : all >> dropped as u32;
    const u128 rest = all << (128 - dropped) as u32;
    if (rest > topBit || rest == topBit && (kept & 1) != 0) { kept += 1; }
    if (!format.hasLeadingBit) {
        // The leading bit adds one to the exponent, and so does a carry out of the fraction.
        if (exponent < smallest) { return sign | kept; }
        const u128 field = (exponent + format.largestExponent - 1) as u128;
        return sign | (field << fractionBits(format)) + kept;
    }
    i32 field = exponent + format.largestExponent;
    if (exponent < smallest) { field = (kept >> 63) as i32; }
    if (kept >> 64 != 0) {
        kept >>= 1;
        field += 1;
        if (exponent == format.largestExponent) { return infinityBits(format, isNegative); }
    }
    return sign | (field as u128) << 64 | kept;
}

u128 packNumber(*const Format format, *const Number number) {
    switch (number.kind) {
    case .zero: return signBit(format, number.isNegative);
    case .finite:
        return pack(format, number.isNegative, number.exponent, number.mantissa, false);
    case .infinity: return infinityBits(format, number.isNegative);
    case .nan: return nanBits(format);
    }
}

// A finite number with a longer mantissa, for exact products. The first bit is set.
struct WideNumber {
    u256 mantissa;
    i32 exponent;
    bool isNegative;
}

WideNumber widen(*const Number number) {
    return {(number.mantissa as u256) << 128, number.exponent, number.isNegative};
}

WideNumber multiply(*const Number left, *const Number right) {
    u256 product = (left.mantissa as u256) * (right.mantissa as u256);
    i32 exponent = left.exponent + right.exponent + 1;
    if (product >> 255 == 0) {
        product <<= 1;
        exponent -= 1;
    }
    return {product, exponent, left.isNegative != right.isNegative};
}

u128 packWide(*const Format format, *const WideNumber number) {
    return pack(format, number.isNegative, number.exponent,
                @truncate(u128, number.mantissa >> 128),
                @truncate(u128, number.mantissa) != 0);
}

u128 add(*const Format format, WideNumber left, WideNumber right) {
    if (left.exponent < right.exponent ||
        left.exponent == right.exponent && left.mantissa < right.mantissa) {
        const WideNumber other = left;
        left = right;
        right = other;
    }
    // Two free bits at the top make room for a carry. Bits that get lost only matter for
    // rounding, so one bit stands for all of them.
    const u256 large = left.mantissa >> 2;
    u256 small = right.mantissa >> 2;
    const u32 distance = (left.exponent - right.exponent) as u32;
    if (distance >= 254) {
        small = 1;
    } else if (distance != 0) {
        const u256 lost = small << (256 - distance);
        small = small >> distance | (lost != 0 ? 1 : 0);
    }
    u256 sum = left.isNegative == right.isNegative ? large + small : large - small;
    if (sum == 0) { return 0; }
    const u32 shift = @truncate(u32, @leadingZeros(sum));
    const WideNumber result = {sum << shift, left.exponent + 2 - (shift as i32), left.isNegative};
    return packWide(format, &result);
}

export u128 __blitz_floatAdd(u64 kind, u128 a, u128 b) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    if (left.kind == .nan || right.kind == .nan) { return nanBits(format); }
    if (left.kind == .infinity && right.kind == .infinity) {
        return left.isNegative == right.isNegative ? a : nanBits(format);
    }
    if (left.kind == .zero && right.kind == .zero) { return a & b; }
    if (left.kind == .infinity || right.kind == .zero) { return packNumber(format, &left); }
    if (right.kind == .infinity || left.kind == .zero) { return packNumber(format, &right); }
    return add(format, widen(&left), widen(&right));
}

export u128 __blitz_floatMultiply(u64 kind, u128 a, u128 b) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    const bool isNegative = left.isNegative != right.isNegative;
    if (left.kind == .nan || right.kind == .nan) { return nanBits(format); }
    if (left.kind == .infinity || right.kind == .infinity) {
        return left.kind == .zero || right.kind == .zero ? nanBits(format)
                                                         : infinityBits(format, isNegative);
    }
    if (left.kind == .zero || right.kind == .zero) { return signBit(format, isNegative); }
    const WideNumber product = multiply(&left, &right);
    return packWide(format, &product);
}

// operands[0] * operands[1] + operands[2], rounded once.
export u128 __blitz_floatMultiplyAdd(u64 kind, *const u128 operands) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, operands[0]);
    const Number right = unpack(format, operands[1]);
    const Number addend = unpack(format, operands[2]);
    const bool isNegative = left.isNegative != right.isNegative;
    if (left.kind == .nan || right.kind == .nan || addend.kind == .nan) { return nanBits(format); }
    if (left.kind == .infinity || right.kind == .infinity) {
        const bool isInvalid = left.kind == .zero || right.kind == .zero ||
                               addend.kind == .infinity && addend.isNegative != isNegative;
        return isInvalid ? nanBits(format) : infinityBits(format, isNegative);
    }
    if (left.kind == .zero || right.kind == .zero) {
        return addend.kind == .zero ? signBit(format, isNegative && addend.isNegative)
                                    : packNumber(format, &addend);
    }
    if (addend.kind == .infinity) { return packNumber(format, &addend); }
    const WideNumber product = multiply(&left, &right);
    return addend.kind == .zero ? packWide(format, &product)
                                : add(format, product, widen(&addend));
}

export u128 __blitz_floatDivide(u64 kind, u128 a, u128 b) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    const bool isNegative = left.isNegative != right.isNegative;
    if (left.kind == .nan || right.kind == .nan || left.kind == right.kind && left.kind != .finite) {
        return nanBits(format);
    }
    if (left.kind == .infinity || right.kind == .zero) { return infinityBits(format, isNegative); }
    if (left.kind == .zero || right.kind == .infinity) { return signBit(format, isNegative); }
    const u256 dividend = (left.mantissa as u256) << 127;
    const u256 wide = dividend / (right.mantissa as u256);
    const bool hasRest = wide * (right.mantissa as u256) != dividend;
    u128 quotient = @truncate(u128, wide);
    i32 exponent = left.exponent - right.exponent;
    if (quotient < topBit) {
        quotient <<= 1;
        exponent -= 1;
    }
    return pack(format, isNegative, exponent, quotient, hasRest);
}

)"
                                      R"(// The exact remainder, with the sign of the dividend.
export u128 __blitz_floatRemainder(u64 kind, u128 a, u128 b) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    if (left.kind == .nan || right.kind == .nan || left.kind == .infinity || right.kind == .zero) {
        return nanBits(format);
    }
    if (left.kind == .zero || right.kind == .infinity || left.exponent < right.exponent) {
        return packNumber(format, &left);
    }
    // Long division, one bit after the other.
    u128 rest = left.mantissa >> 1;
    const u128 divisor = right.mantissa >> 1;
    for (i32 step = left.exponent - right.exponent; ; step -= 1) {
        if (rest >= divisor) { rest -= divisor; }
        if (step == 0 || rest == 0) { break; }
        rest <<= 1;
    }
    if (rest == 0) { return signBit(format, left.isNegative); }
    const u32 shift = @truncate(u32, @leadingZeros(rest));
    return pack(format, left.isNegative, right.exponent + 1 - (shift as i32), rest << shift, false);
}

export u128 __blitz_floatSquareRoot(u64 kind, u128 a) {
    const *const Format format = &formats[kind];
    const Number number = unpack(format, a);
    if (number.kind == .zero) { return a; }
    if (number.kind == .nan || number.isNegative) { return nanBits(format); }
    if (number.kind == .infinity) { return a; }
    // With an even exponent, the root of the mantissa is the mantissa of the root. Each step
    // looks at two more bits and finds one bit of the root.
    u256 left = (number.mantissa as u256) << ((number.exponent & 1) == 0 ? 127 : 128) as u32;
    u256 rest = 0;
    u256 root = 0;
    for (u32 step in 0..128) {
        rest = rest << 2 | left >> 254;
        left <<= 2;
        const u256 trial = root << 2 | 1;
        root <<= 1;
        if (rest >= trial) {
            rest -= trial;
            root |= 1;
        }
    }
    return pack(format, false, number.exponent >> 1, @truncate(u128, root), rest != 0);
}

// The modes are those of RoundingMode: nearest and even, nearest and away from zero, toward
// zero, down, up.
export u128 __blitz_floatRound(u64 kind, u128 a, u64 mode) {
    const *const Format format = &formats[kind];
    const Number number = unpack(format, a);
    if (number.kind != .finite || number.exponent >= format.precision - 1) {
        return packNumber(format, &number);
    }
    u128 whole = 0;
    u128 rest = 1; // The part behind the point, or something small instead of a tiny part.
    if (number.exponent >= -1) {
        const u32 dropped = (127 - number.exponent) as u32;
        whole = dropped == 128 ? 0 : number.mantissa >> dropped;
        rest = number.mantissa << (128 - dropped);
    }
    bool isUp = false;
    switch (mode) {
    case 0: isUp = rest > topBit || rest == topBit && (whole & 1) != 0;
    case 1: isUp = rest >= topBit;
    case 3: isUp = number.isNegative && rest != 0;
    case 4: isUp = !number.isNegative && rest != 0;
    else: isUp = false;
    }
    if (isUp) { whole += 1; }
    if (whole == 0) { return signBit(format, number.isNegative); }
    const u32 shift = @truncate(u32, @leadingZeros(whole));
    return pack(format, number.isNegative, 127 - (shift as i32), whole << shift, false);
}

i32 order(*const Number left, *const Number right) {
    if (left.kind == .zero && right.kind == .zero) { return 0; }
    const i32 whenLarger = left.isNegative ? -1 : 1;
    if (left.kind == .zero) { return right.isNegative ? 1 : -1; }
    if (right.kind == .zero || left.isNegative != right.isNegative) { return whenLarger; }
    if (left.kind != right.kind) { return left.kind == .infinity ? whenLarger : -whenLarger; }
    if (left.kind == .infinity) { return 0; }
    if (left.exponent != right.exponent) {
        return left.exponent > right.exponent ? whenLarger : -whenLarger;
    }
    if (left.mantissa == right.mantissa) { return 0; }
    return left.mantissa > right.mantissa ? whenLarger : -whenLarger;
}

// 1 for less, 2 for equal, 4 for greater, and 8 if one of them is not a number.
export u64 __blitz_floatCompare(u64 kind, u128 a, u128 b) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    if (left.kind == .nan || right.kind == .nan) { return 8; }
    const i32 result = order(&left, &right);
    return result < 0 ? 1 : result == 0 ? 2 : 4;
}

// The larger or smaller number, where -0 is below 0. `prefersNumbers` tells what to do if only
// one of them is a number.
export u128 __blitz_floatLimit(u64 kind, u128 a, u128 b, bool wantsLarger, bool prefersNumbers) {
    const *const Format format = &formats[kind];
    const Number left = unpack(format, a);
    const Number right = unpack(format, b);
    if (left.kind == .nan || right.kind == .nan) {
        if (!prefersNumbers || left.kind == right.kind) { return nanBits(format); }
        return packNumber(format, left.kind == .nan ? &right : &left);
    }
    i32 result = order(&left, &right);
    if (result == 0 && left.isNegative != right.isNegative) { result = left.isNegative ? -1 : 1; }
    return packNumber(format, (result > 0) == wantsLarger ? &left : &right);
}

export u128 __blitz_floatConvert(u64 from, u64 to, u128 a) {
    const Number number = unpack(&formats[from], a);
    return packNumber(&formats[to], &number);
}

// One of the bits of FloatClass.
export u64 __blitz_floatClass(u64 kind, u128 a) {
    const *const Format format = &formats[kind];
    const Number number = unpack(format, a);
    switch (number.kind) {
    case .nan:
        const bool isQuiet = (a >> (format.precision - 2) as u32 & 1) != 0 &&
                             (!format.hasLeadingBit || (a >> 63 & 1) != 0);
        return isQuiet ? 2 : 1;
    case .infinity: return number.isNegative ? 4 : 512;
    case .zero: return number.isNegative ? 32 : 64;
    case .finite:
        if (number.exponent < 1 - format.largestExponent) { return number.isNegative ? 16 : 128; }
        return number.isNegative ? 8 : 256;
    }
}

// Rounds a number without a sign, and gives it one.
export u128 __blitz_floatFromWords(u64 kind, *const u64 words, u64 count, bool isNegative) {
    const *const Format format = &formats[kind];
    const u64 size = usedWords(words, count);
    if (size == 0) { return 0; }
    const u64 shift = @leadingZeros(words[size - 1]);
    // The first three words hold all bits of the mantissa.
    u192 first = 0;
    for (u64 i in 0..3) { first = first << 64 | (i < size ? words[size - 1 - i] as u192 : 0); }
    first <<= shift;
    bool hasMore = @truncate(u64, first) != 0;
    for (u64 i = 3; i < size; i += 1) { hasMore = hasMore || words[size - 1 - i] != 0; }
    const i32 exponent = (size * 64 - shift - 1) as i32;
    return pack(format, isNegative, exponent, @truncate(u128, first >> 64), hasMore);
}

// Rounds toward zero to an integer of any width, or gives the nearest one that fits, and 0 for
// something that is not a number. Tells whether the number fits.
export bool __blitz_floatToWords(u64 kind, u128 a, *u64 words, u64 width, bool isSigned) {
    const Number number = unpack(&formats[kind], a);
    const u64 count = (width + 63) / 64;
    for (u64 i in 0..count) { words[i] = 0; }
    if (number.kind == .nan) { return false; }
    if (number.kind == .zero || number.kind == .finite && number.exponent < 0) { return true; }
    // The number has this many bits before the point.
    const u64 length = number.kind == .infinity ? 0xffffffff : number.exponent as u64 + 1;
    const u64 limit = isSigned ? width - 1 : width;
    bool isTooLarge = length > limit || number.isNegative && !isSigned;
    if (isTooLarge && isSigned && number.isNegative && length == width) {
        // Only the smallest integer has one more bit.
        const u64 fraction = 128 - (length < 128 ? length : 128);
        isTooLarge = number.mantissa >> fraction << fraction != topBit;
    }
    if (isTooLarge) {
        // All ones without a sign, 0111... or 1000... with one.
        const bool hasOnes = !number.isNegative;
        for (u64 i in 0..count) { words[i] = hasOnes ? 0xffffffffffffffff : 0; }
        if (isSigned) { words[count - 1] ^= 1 << (width - 1) % 64; }
        return false;
    }
    u192 all = number.mantissa as u192;
    u64 place = 0;
    if (length <= 128) {
        all >>= 128 - length;
    } else {
        place = (length - 128) / 64;
        all <<= (length - 128) % 64;
    }
    for (u64 i in 0..3) {
        if (place + i < count) { words[place + i] = @truncate(u64, all); }
        all >>= 64;
    }
    if (number.isNegative) {
        bool carry = true;
        for (u64 i in 0..count) {
            (u64 word, bool next) = @addCarry(~words[i], 0, carry);
            words[i] = word;
            carry = next;
        }
    }
    return true;
}
)";

} // namespace blitz
