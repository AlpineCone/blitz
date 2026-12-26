// The parts of the test program that every way of linking has.
#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    // Reports a wrong result.
    void expect(int condition, const char* description);
    int failureCount(void);

    void testOtherFile(void);
    void testErrors(void);

    extern int sharedZeros[1000]; // Without an initial value, in two files.
    extern __thread int otherThreadValue;
    extern __thread int otherThreadZeros[100];
    int otherSelected(void);
    const char* otherText(void);
    int isMissing(void) __attribute__((weak)); // Nobody defines it.
    int isOverridden(void);
    extern int startOrder[3];

#ifdef __cplusplus
}
#endif
