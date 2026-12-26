#include "base/executableMemory.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace blitz
{

#ifdef _WIN32

ExecutableMemory::ExecutableMemory(std::size_t size)
{
    void* const start = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (start != nullptr)
    {
        content = {static_cast<std::uint8_t*>(start), size};
    }
}

ExecutableMemory::~ExecutableMemory()
{
    if (!content.empty())
    {
        VirtualFree(content.data(), 0, MEM_RELEASE);
    }
}

std::size_t ExecutableMemory::pageSize()
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwPageSize;
}

bool ExecutableMemory::protect(std::size_t offset, std::size_t size, MemoryAccess access)
{
    const DWORD wanted = access == MemoryAccess::Write  ? PAGE_READWRITE
                         : access == MemoryAccess::Read ? PAGE_READONLY
                                                        : PAGE_EXECUTE_READ;
    DWORD before = 0;
    std::uint8_t* const start = content.data() + offset;
    return VirtualProtect(start, size, wanted, &before) != 0 &&
           (access != MemoryAccess::Execute ||
            FlushInstructionCache(GetCurrentProcess(), start, size) != 0);
}

#else

ExecutableMemory::ExecutableMemory(std::size_t size)
{
    void* const start =
        mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (start != MAP_FAILED)
    {
        content = {static_cast<std::uint8_t*>(start), size};
    }
}

ExecutableMemory::~ExecutableMemory()
{
    if (!content.empty())
    {
        munmap(content.data(), content.size());
    }
}

std::size_t ExecutableMemory::pageSize()
{
    return static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
}

bool ExecutableMemory::protect(std::size_t offset, std::size_t size, MemoryAccess access)
{
    const int wanted = access == MemoryAccess::Write  ? PROT_READ | PROT_WRITE
                       : access == MemoryAccess::Read ? PROT_READ
                                                      : PROT_READ | PROT_EXEC;
    std::uint8_t* const start = content.data() + offset;
    if (mprotect(start, size, wanted) != 0)
    {
        return false;
    }
    if (access == MemoryAccess::Execute)
    {
        // Some processors have to be told that instructions changed.
        __builtin___clear_cache(reinterpret_cast<char*>(start),
                                reinterpret_cast<char*>(start + size));
    }
    return true;
}

#endif

} // namespace blitz
