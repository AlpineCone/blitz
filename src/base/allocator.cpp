#include "blitz/base/allocator.hpp"

#include "blitz/base/assert.hpp"

#include <new>

namespace blitz
{
namespace
{

class SystemAllocator final : public Allocator
{
public:
    void* allocate(std::size_t size, std::size_t alignment) override
    {
        void* memory = ::operator new(size, std::align_val_t{alignment}, std::nothrow);
        if (memory == nullptr) [[unlikely]]
        {
            fatalError("out of memory");
        }
        return memory;
    }

    void deallocate(void* memory, std::size_t /*size*/, std::size_t alignment) noexcept override
    {
        ::operator delete(memory, std::align_val_t{alignment});
    }
};

} // namespace

Allocator& systemAllocator()
{
    static SystemAllocator allocator;
    return allocator;
}

} // namespace blitz
