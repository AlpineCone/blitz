#include "base/deepStack.hpp"

#include <cstddef>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace blitz
{

namespace
{

// Only the part that is used takes up memory.
constexpr std::size_t StackSize = std::size_t{sizeof(void*) == 8 ? 256 : 32} << 20;

#ifdef _WIN32

DWORD WINAPI runWork(void* work)
{
    (*static_cast<const FunctionRef<void()>*>(work))();
    return 0;
}

#else

void* runWork(void* work)
{
    (*static_cast<const FunctionRef<void()>*>(work))();
    return nullptr;
}

#endif

} // namespace

#ifdef _WIN32

void runOnDeepStack(FunctionRef<void()> work)
{
    const HANDLE thread = CreateThread(nullptr, StackSize, runWork, &work,
                                       STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread == nullptr)
    {
        work();
        return;
    }
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

#else

void runOnDeepStack(FunctionRef<void()> work)
{
    pthread_attr_t attributes;
    pthread_t thread;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, StackSize);
    const bool hasStarted = pthread_create(&thread, &attributes, runWork, &work) == 0;
    pthread_attr_destroy(&attributes);
    if (!hasStarted)
    {
        work();
        return;
    }
    pthread_join(thread, nullptr);
}

#endif

} // namespace blitz
