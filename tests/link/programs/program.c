// Checks what the linker did, from inside of the program.

#include "parts.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static int failures;

void expect(int condition, const char* description)
{
    if (!condition)
    {
        ++failures;
        printf("wrong: %s\n", description);
    }
}

int failureCount(void)
{
    return failures;
}

int sharedZeros[1000];
int startOrder[3];
static int startCount;

__attribute__((constructor(300))) static void startSecond(void)
{
    startOrder[1] = ++startCount;
}

__attribute__((constructor(200))) static void startFirst(void)
{
    startOrder[0] = ++startCount;
}

__attribute__((constructor)) static void startLast(void)
{
    startOrder[2] = ++startCount;
}

// The linker provides the start and the end of sections with such names.
struct Entry
{
    int value;
};

__attribute__((section("entries"), used)) static const struct Entry first = {10};
__attribute__((section("entries"), used)) static const struct Entry second = {20};
extern const struct Entry __start_entries[] __attribute__((visibility("hidden")));
extern const struct Entry __stop_entries[] __attribute__((visibility("hidden")));

__attribute__((weak)) int isOverridden(void)
{
    return 0;
}

static void* runThread(void* argument)
{
    (void)argument;
    expect(otherThreadValue == 5, "a new thread starts with the initial value");
    expect(otherThreadZeros[99] == 0, "a new thread starts with zeros");
    expect(((unsigned long)&otherThreadZeros & 63) == 0, "thread-local variables are aligned");
    otherThreadValue = 6;
    otherThreadZeros[99] = 1;
    return NULL;
}

static void testThreads(void)
{
    pthread_t thread;
    expect(pthread_create(&thread, NULL, runThread, NULL) == 0, "a thread starts");
    pthread_join(thread, NULL);
    expect(otherThreadValue == 5, "threads have their own variables");
    expect(otherThreadZeros[99] == 0, "threads have their own zeros");
}

int main(int count, char** arguments)
{
    expect(startOrder[0] == 1 && startOrder[1] == 2 && startOrder[2] == 3,
           "constructors run in order");
    expect(__stop_entries - __start_entries == 2, "a section has a start and an end");
    expect(__start_entries[0].value + __start_entries[1].value == 30, "its content is there");
    expect(isMissing == 0, "a missing weak function has no address");
    expect(isOverridden() == 1, "a strong definition wins");
    expect(otherSelected() == 77, "a function chooses another one");
    int (*volatile selected)(void) = otherSelected;
    expect(selected() == 77, "such a function has an address");
    expect(strcmp(otherText(), "text in several files") == 0, "text is there");
    volatile double two = 2;
    expect(fabs(sqrt(two) * sqrt(two) - 2) < 1e-9, "the mathematical library works");
    char text[64];
    snprintf(text, sizeof(text), "%s %.3f", "number", 1.5);
    expect(strcmp(text, "number 1.500") == 0, "printing works");
    expect(count == 1 && arguments[0][0] != 0, "the arguments are there");
    testOtherFile();
    testThreads();
    testErrors();
    puts(failures == 0 ? "fine" : "failed");
    return failures == 0 ? 0 : 1;
}
