// A shared library that uses everything a linker has to get right.
#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    extern int libraryCounter;
    extern int libraryAlias; // Another name for `libraryCounter`.
    extern const int libraryConstants[4];
    extern int (*const libraryTable[2])(int);
    extern __thread int libraryThreadValue;

    int libraryAdd(int value);
    int libraryTwice(int value);
    int libraryNextThreadValue(void);
    int libraryLocalThreadSum(void);
    int librarySeesCounter(void);
    int librarySelected(void);
    int libraryStarted(void);

    // Returns the address that the library sees for one of its functions.
    typedef int (*LibraryFunction)(int);
    LibraryFunction libraryFindTwice(void);

    // Calls a function that the program defines, and one that it may replace.
    int programCallback(int value);
    int libraryCallsProgram(int value);
    int libraryReplaceable(void);
    int libraryCallsReplaceable(void);

    // Has an old and a new version.
    int libraryVersioned(void);

#ifdef __cplusplus
}

struct LibraryError
{
    int code;
    virtual ~LibraryError();
};

int libraryThrows(int code);
int libraryCatches(void (*function)());
#endif
