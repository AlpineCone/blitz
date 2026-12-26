#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/lil/evaluate.hpp"
#include "blitz/lil/module.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace blitz::lil
{

// Who an allocation belongs to. The program itself may only free heap memory.
enum class Region : std::uint8_t
{
    Heap,
    Stack,
    Static, // Globals and functions.
};

// The memory of an interpreted program. It knows every allocation, which bytes are poison and
// which allocation each stored pointer belongs to, so it can report every invalid access.
class Memory
{
public:
    Memory(const DataLayout& dataLayout, std::uint64_t sizeLimit)
        : layout(dataLayout), limit(sizeLimit)
    {}

    // Makes an allocation filled with poison and returns a pointer to it. Fails when the
    // program needs more memory than the limit. `label` names it in messages.
    Result<Scalar> allocate(std::uint64_t size, std::uint64_t alignment, std::string label,
                            Region region = Region::Heap);
    // For the program. The pointer must point to the start of heap memory that still exists.
    Result<void> free(const Scalar& pointer);
    // For the interpreter. Ends an allocation of any region, whether it is live or not.
    void release(const Scalar& pointer);

    // An empty result means success. A failure describes the undefined behavior.
    // With `freezes`, poison bytes read as zero instead of making the result poison.
    Result<RuntimeValue> load(Type type, const Scalar& pointer, std::uint64_t alignment,
                              std::uint32_t vectorScale = 1, bool freezes = false);
    Result<void> store(const RuntimeValue& value, const Scalar& pointer, std::uint64_t alignment);
    Result<void> move(const Scalar& to, const Scalar& from, std::uint64_t size,
                      std::uint64_t alignment, bool mayOverlap);
    Result<void> fill(const Scalar& to, const Scalar& byte, std::uint64_t size,
                      std::uint64_t alignment);
    // For the host program. Reading fails on poison bytes.
    Result<std::vector<std::uint8_t>> readBytes(const Scalar& pointer, std::uint64_t size);
    Result<void> writeBytes(const Scalar& pointer, std::span<const std::uint8_t> bytes);

    // The content of an allocation from its start. Poison reads as zero.
    struct StoredPointer
    {
        std::uint64_t offset;
        std::uint64_t address;
        Origin origin;
    };

    struct Snapshot
    {
        std::vector<std::uint8_t> bytes;
        std::vector<StoredPointer> pointers; // Ordered by offset.
    };

    [[nodiscard]] Snapshot snapshot(const Scalar& pointer) const;

    // Lets pointers made from integers access the allocation.
    void expose(const Scalar& pointer);
    void setConst(const Scalar& pointer);
    // Ends or restarts the life of a stack slot. Its content becomes poison.
    void setLive(const Scalar& pointer, bool isLive);
    // Whether the address lies inside the allocation of the pointer or just past its end.
    [[nodiscard]] bool isInbounds(const Scalar& pointer) const;

private:
    // The allocation that a stored pointer belongs to, and which of its bytes this one is.
    struct PointerByte
    {
        Origin origin = NoOrigin;
        std::uint8_t index = 0;
    };

    struct Allocation
    {
        std::uint64_t address = 0;
        std::uint64_t size = 0;
        std::string label;
        Region region = Region::Heap;
        bool isLive = true;
        bool isConst = false;
        bool isExposed = false;
        std::vector<std::uint8_t> bytes;
        std::vector<bool> poison;
        std::vector<PointerByte> pointers; // Empty until a pointer is stored.
    };

    // A checked range inside one allocation.
    struct Range
    {
        Allocation* allocation;
        std::size_t offset;
    };

    Result<Range> find(const Scalar& pointer, std::uint64_t size, std::uint64_t alignment,
                       bool isWrite);
    // The allocation a pointer may use, or null.
    [[nodiscard]] Allocation* owner(const Scalar& pointer);
    [[nodiscard]] const Allocation* owner(const Scalar& pointer) const;
    void loadScalar(Allocation& allocation, std::uint64_t bitOffset, std::uint32_t storageBits,
                    Scalar& target, bool isPointer, bool freezes);
    void storeScalar(Allocation& allocation, std::uint64_t bitOffset, std::uint32_t storageBits,
                     const Scalar& value, bool isPointer);

    DataLayout layout;
    std::uint64_t limit;
    std::uint64_t used = 0;
    std::uint64_t nextAddress = 0x10000; // Leaves small addresses invalid, like real systems.
    // The position gives the origin. Freed allocations are null.
    std::vector<std::unique_ptr<Allocation>> allocations;
    std::map<std::uint64_t, Origin> origins; // Allocations by address.
};

} // namespace blitz::lil
