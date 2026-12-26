#include "runtime/numbers.hpp"

namespace blitz
{

const std::string_view NumberLibrary = R"(
module numbers;

// Wide integers are arrays of words with the lowest one first.

// The number of words without the zeros at the top.
u64 usedWords(*const u64 words, u64 count) {
    while (count != 0 && words[count - 1] == 0) { count -= 1; }
    return count;
}

export void __blitz_multiply(*u64 result, *const u64 left, *const u64 right, u64 count,
                             u64 resultCount) {
    for (u64 i in 0..resultCount) { result[i] = 0; }
    for (u64 row in 0..count) {
        const u64 factor = left[row];
        if (factor == 0) { continue; }
        u64 carry = 0;
        for (u64 column in 0..@min(count, resultCount - row)) {
            const u128 sum = (factor as u128) * (right[column] as u128) +
                             (result[row + column] as u128) + (carry as u128);
            result[row + column] = @truncate(u64, sum);
            carry = @truncate(u64, sum >> 64);
        }
        if (row + count < resultCount) { result[row + count] = carry; }
    }
}

// Divides a number of two words, whose upper one is less than the divisor. This is long division
// with digits of 32 bits.
(u64, u64) divideWide(u64 high, u64 low, u64 divisor) {
    const u64 shift = @leadingZeros(divisor);
    const u64 d = divisor << shift;
    const u64 dHigh = d >> 32;
    const u64 dLow = d & 0xffffffff;
    u64 rest = shift == 0 ? high : high << shift | low >> (64 - shift);
    const u64 tail = low << shift;
    u64 quotient = 0;
    for (u64 half in 0..2) {
        const u64 digit = half == 0 ? tail >> 32 : tail & 0xffffffff;
        u64 guess = rest / dHigh;
        u64 left = rest - guess * dHigh;
        while (guess >> 32 != 0 || guess * dLow > (left << 32 | digit)) {
            guess -= 1;
            left += dHigh;
            if (left >> 32 != 0) { break; }
        }
        rest = (rest << 32 | digit) - guess * d;
        quotient = quotient << 32 | guess;
    }
    return {quotient, rest >> shift};
}

(u128, u128) divideDouble(u128 left, u128 right) {
    const u64 leftLow = @truncate(u64, left);
    const u64 leftHigh = @truncate(u64, left >> 64);
    const u64 rightLow = @truncate(u64, right);
    const u64 rightHigh = @truncate(u64, right >> 64);
    if (rightHigh == 0) {
        // This also traps for zero.
        if (leftHigh == 0) { return {(leftLow / rightLow) as u128, (leftLow % rightLow) as u128}; }
        const u64 upper = leftHigh / rightLow;
        (u64 lower, u64 rest) = divideWide(leftHigh % rightLow, leftLow, rightLow);
        return {(upper as u128) << 64 | (lower as u128), rest as u128};
    }
    // The quotient has one word. Dividing by the first 64 bits of the divisor makes it at most
    // two too large, and after halving the dividend at most one.
    const u64 shift = @leadingZeros(rightHigh);
    const u64 divisor = @truncate(u64, right << shift >> 64);
    const u128 half = left >> 1;
    u64 quotient = divideWide(@truncate(u64, half >> 64), @truncate(u64, half), divisor).0;
    quotient = quotient >> (63 - shift);
    if (quotient != 0) { quotient -= 1; }
    u128 rest = left - (quotient as u128) * right;
    if (rest >= right) {
        quotient += 1;
        rest -= right;
    }
    return {quotient as u128, rest};
}

export u128 __blitz_divide128(u128 left, u128 right) { return divideDouble(left, right).0; }

export u128 __blitz_remainder128(u128 left, u128 right) { return divideDouble(left, right).1; }

// Long division, known as algorithm D of Knuth.
export void __blitz_divide(*u64 quotient, *u64 remainder, *const u64 left, *const u64 right,
                           u64 count) {
    const u64 size = usedWords(right, count);
    const u64 leftSize = usedWords(left, count);
    for (u64 i in 0..count) {
        quotient[i] = 0;
        remainder[i] = 0;
    }
    if (size <= 1) {
        const u64 divisor = right[0];
        u64 rest = left[0] % divisor; // Traps for zero.
        if (leftSize <= 1) {
            quotient[0] = left[0] / divisor;
            remainder[0] = rest;
            return;
        }
        rest = 0;
        for (u64 i = leftSize; i != 0; i -= 1) {
            (u64 digit, u64 next) = divideWide(rest, left[i - 1], divisor);
            quotient[i - 1] = digit;
            rest = next;
        }
        remainder[0] = rest;
        return;
    }
    if (leftSize < size) {
        for (u64 i in 0..leftSize) { remainder[i] = left[i]; }
        return;
    }
    // Shifts both so that the divisor starts with a set bit, which makes the guesses good.
    const u64 shift = @leadingZeros(right[size - 1]);
    *u64 divisor = @pointerCast(*u64, @stackAllocate((size * 8) as usize));
    *u64 rest = @pointerCast(*u64, @stackAllocate((leftSize * 8 + 8) as usize));
    u64 below = 0;
    for (u64 i in 0..size) {
        divisor[i] = shift == 0 ? right[i] : right[i] << shift | below >> (64 - shift);
        below = right[i];
    }
    below = 0;
    for (u64 i in 0..leftSize) {
        rest[i] = shift == 0 ? left[i] : left[i] << shift | below >> (64 - shift);
        below = left[i];
    }
    rest[leftSize] = shift == 0 ? 0 : below >> (64 - shift);

    const u64 first = divisor[size - 1];
    const u64 second = divisor[size - 2];
    for (u64 place = leftSize - size + 1; place != 0; place -= 1) {
        *u64 part = rest + (place - 1);
        u64 guess = 0xffffffffffffffff;
        u64 excess = 0;
        bool isGood = false; // The guess is at most one too large.
        if (part[size] < first) {
            (u64 digit, u64 next) = divideWide(part[size], part[size - 1], first);
            guess = digit;
            excess = next;
        } else {
            excess = part[size - 1] + first;
            isGood = excess < first;
        }
        while (!isGood && (guess as u128) * (second as u128) >
                           ((excess as u128) << 64 | (part[size - 2] as u128))) {
            guess -= 1;
            excess += first;
            isGood = excess < first;
        }
        u64 carry = 0;
        bool borrow = false;
        for (u64 i in 0..size) {
            const u128 product = (guess as u128) * (divisor[i] as u128) + (carry as u128);
            carry = @truncate(u64, product >> 64);
            (u64 difference, bool next) =
                @subtractBorrow(part[i], @truncate(u64, product), borrow);
            part[i] = difference;
            borrow = next;
        }
        (u64 top, bool isTooLarge) = @subtractBorrow(part[size], carry, borrow);
        part[size] = top;
        if (isTooLarge) {
            guess -= 1;
            bool over = false;
            for (u64 i in 0..size) {
                (u64 sum, bool next) = @addCarry(part[i], divisor[i], over);
                part[i] = sum;
                over = next;
            }
            part[size] += over ? 1 : 0;
        }
        quotient[place - 1] = guess;
    }
    for (u64 i in 0..size) {
        remainder[i] = shift == 0 ? rest[i] : rest[i] >> shift | rest[i + 1] << (64 - shift);
    }
}

// The first 64 bits of a number that is not zero. The last one is also set if any bit behind
// them is, so that rounding again gives the right result.
u64 firstBits(*const u64 words, u64 size) {
    const u64 shift = @leadingZeros(words[size - 1]);
    u64 bits = words[size - 1] << shift;
    if (size > 1) {
        const u64 next = words[size - 2];
        u64 rest = next << shift;
        if (shift != 0) { bits |= next >> (64 - shift); }
        for (u64 i in 0..size - 2) { rest |= words[i]; }
        if (rest != 0) { bits |= 1; }
    }
    return bits;
}

export f64 __blitz_wordsToF64(*const u64 words, u64 count) {
    const u64 size = usedWords(words, count);
    if (size <= 1) { return words[0] as f64; }
    const u64 exponent = (size - 1) * 64 - @leadingZeros(words[size - 1]);
    if (exponent > 1023) { return @bitCast(f64, 0x7ff0000000000000 as u64); }
    return (firstBits(words, size) as f64) * @bitCast(f64, exponent + 1023 << 52);
}

export f32 __blitz_wordsToF32(*const u64 words, u64 count) {
    const u64 size = usedWords(words, count);
    if (size <= 1) { return words[0] as f32; }
    const u64 exponent = (size - 1) * 64 - @leadingZeros(words[size - 1]);
    if (exponent > 127) { return @bitCast(f32, 0x7f800000 as u32); }
    return (firstBits(words, size) as f32) * @bitCast(f32, (exponent + 127 << 23) as u32);
}

export void __blitz_f64ToWords(f64 value, *u64 words, u64 count) {
    for (u64 i in 0..count) { words[i] = 0; }
    const u64 bits = @bitCast(u64, value);
    const u64 exponent = bits >> 52;
    if (exponent < 1023) { return; }
    const u64 fraction = bits & 0xfffffffffffff | 0x10000000000000;
    if (exponent <= 1075) {
        words[0] = fraction >> (1075 - exponent);
        return;
    }
    const u64 place = (exponent - 1075) / 64;
    const u64 shift = (exponent - 1075) % 64;
    words[place] = fraction << shift;
    if (shift != 0 && place + 1 < count) { words[place + 1] = fraction >> (64 - shift); }
}
)";

} // namespace blitz
