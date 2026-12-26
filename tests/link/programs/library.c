#include "library.h"

int libraryCounter = 100;
extern int libraryAlias __attribute__((alias("libraryCounter")));
const int libraryConstants[4] = {1, 2, 3, 4};
__thread int libraryThreadValue = 7;
static __thread int hiddenValue = 20;
static __thread int hiddenZero;
static int started;

int (*const libraryTable[2])(int) = {libraryAdd, libraryTwice};

__attribute__((constructor)) static void start(void)
{
    started += 1;
}

int libraryStarted(void)
{
    return started;
}

int libraryAdd(int value)
{
    libraryCounter += value;
    return libraryCounter;
}

int libraryTwice(int value)
{
    return value * 2;
}

LibraryFunction libraryFindTwice(void)
{
    return libraryTwice;
}

int librarySeesCounter(void)
{
    return libraryCounter;
}

int libraryNextThreadValue(void)
{
    return ++libraryThreadValue;
}

int libraryLocalThreadSum(void)
{
    ++hiddenZero;
    return hiddenValue + hiddenZero;
}

static int selectedOne(void)
{
    return 41;
}

__attribute__((used)) static int (*chooseSelected(void))(void)
{
    return selectedOne;
}

int librarySelected(void) __attribute__((ifunc("chooseSelected")));

int libraryCallsProgram(int value)
{
    return programCallback(value) + 1;
}

// Weak, so that the compiler does not decide to use this one.
__attribute__((weak)) int libraryReplaceable(void)
{
    return 1;
}

int libraryCallsReplaceable(void)
{
    return libraryReplaceable();
}

__asm__(".symver oldVersion, libraryVersioned@LIBRARY_1");
__asm__(".symver newVersion, libraryVersioned@@LIBRARY_2");

__attribute__((used)) int oldVersion(void)
{
    return 1;
}

__attribute__((used)) int newVersion(void)
{
    return 2;
}

int libraryNotExported(void)
{
    return 3;
}
