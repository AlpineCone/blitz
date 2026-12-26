// Uses the shared library in every way that matters to the linker.

#include "library.h"

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <thread>

namespace
{

int Failures = 0;

void expect(bool condition, const char* description)
{
    if (!condition)
    {
        ++Failures;
        std::printf("wrong: %s\n", description);
    }
}

LibraryFunction const FunctionAddress = libraryTwice;
int* const VariableAddress = &libraryCounter;

void throwError()
{
    LibraryError error;
    error.code = 12;
    throw error;
}

} // namespace

extern "C" int programCallback(int value)
{
    return value * 100;
}

// The library uses this one instead of its own.
extern "C" int libraryReplaceable()
{
    return 5;
}

int main(int count, char** arguments)
{
    expect(libraryStarted() == 1, "the library starts");
    expect(libraryAdd(1) == 101 && libraryCounter == 101, "a variable of the library is shared");
    libraryCounter = 200;
    expect(librarySeesCounter() == 200 && libraryAlias == 200, "both see changes");
    expect(*VariableAddress == 200, "its address works");
    expect(libraryConstants[3] == 4 && libraryTable[1](4) == 8, "constants work");
    expect(FunctionAddress == libraryFindTwice() && FunctionAddress(21) == 42,
           "a function has the same address everywhere");
    expect(libraryThreadValue == 7 && libraryNextThreadValue() == 8 && libraryThreadValue == 8,
           "a thread-local variable is shared");
    expect(libraryLocalThreadSum() == 21 && libraryLocalThreadSum() == 22,
           "hidden thread-local variables work");
    std::thread([]
    {
        expect(libraryThreadValue == 7 && libraryNextThreadValue() == 8,
               "another thread has its own variable");
        expect(libraryLocalThreadSum() == 21, "and hidden ones");
    }).join();
    expect(librarySelected() == 41, "a function of the library chooses another one");
    expect(libraryCallsProgram(2) == 201, "the library calls the program");
    expect(libraryCallsReplaceable() == 5, "the program replaces a function");
    expect(libraryVersioned() == 2, "the default version is used");

    try
    {
        libraryThrows(34);
        expect(false, "the library throws");
    }
    catch (const LibraryError& error)
    {
        expect(error.code == 34, "an exception comes from the library");
    }
    expect(libraryCatches(throwError) == 12, "an exception goes to the library");

    void* const self = dlopen(nullptr, RTLD_NOW);
    using Function = int (*)();
    const auto versioned = [&](const char* version)
    { return reinterpret_cast<Function>(dlvsym(self, "libraryVersioned", version)); };
    expect(versioned("LIBRARY_1") != nullptr && versioned("LIBRARY_1")() == 1,
           "the old version exists");
    expect(versioned("LIBRARY_2") != nullptr && versioned("LIBRARY_2")() == 2,
           "the new version exists");
    expect(dlsym(self, "libraryNotExported") == nullptr, "a hidden function stays hidden");

    // Loads the library a second time under another name.
    if (count > 1)
    {
        void* const loaded = dlopen(arguments[1], RTLD_NOW | RTLD_LOCAL);
        expect(loaded != nullptr, loaded == nullptr ? dlerror() : "");
        auto* const add =
            loaded != nullptr
                ? reinterpret_cast<int (*)(int)>(dlsym(loaded, "libraryLocalThreadSum"))
                : nullptr;
        expect(add != nullptr && add(0) != 0, "a library that is loaded later works");
    }
    std::puts(Failures == 0 ? "fine" : "failed");
    return Failures == 0 ? 0 : 1;
}
