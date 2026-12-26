#include "parts.h"

int sharedZeros[1000];
__thread int otherThreadValue = 5;
__thread int otherThreadZeros[100] __attribute__((aligned(64)));
static __thread char small = 3;
static __thread long large = 9;

int isOverridden(void)
{
    return 1;
}

static int selected(void)
{
    return 77;
}

__attribute__((used)) static int (*choose(void))(void)
{
    return selected;
}

int otherSelected(void) __attribute__((ifunc("choose")));

const char* otherText(void)
{
    return "text in several files";
}

static int one(void)
{
    return 1;
}

static int two(void)
{
    return 2;
}

// Addresses in constants, which the loader completes if the program can move.
static int (*const functions[])(void) = {one, two, isOverridden, otherSelected};
static const char* const texts[] = {"first", "second", &"text in several files"[5]};

__attribute__((noinline)) static int choose4(int number)
{
    switch (number)
    {
    case 0:
        return 12;
    case 1:
        return 7;
    case 2:
        return 31;
    case 3:
        return one();
    case 4:
        return two() * 50;
    case 5:
        return number * number * 3;
    default:
        return -1;
    }
}

void testOtherFile(void)
{
    sharedZeros[999] = 4;
    int sum = 0;
    for (int index = 0; index < 4; ++index)
    {
        sum += functions[index]();
    }
    expect(sum == 81, "a table of functions works");
    expect(texts[0][0] == 'f' && texts[1][0] == 's' && texts[2][0] == 'i',
           "a table of texts works");
    volatile int number = 5;
    expect(choose4(number) == 75 && choose4(number - 5) == 12, "jump tables work");
    expect(small == 3 && large == 9, "small thread-local variables work");
    small += 1;
    large += small;
    expect(large == 13, "small thread-local variables can change");
}
