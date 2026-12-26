#include "codegen/backend.hpp"

#include "backend/x86/fastGenerator.hpp"

namespace blitz::codegen
{

std::unique_ptr<FunctionGenerator> createFastGenerator(const CpuFeatures& features)
{
    if (features.arch() == Arch::X86_64)
    {
        return std::make_unique<x86::FastGenerator>(features);
    }
    return nullptr;
}

std::uint8_t paddingByte(Arch arch)
{
    return arch == Arch::X86_64 ? 0xcc : 0;
}

} // namespace blitz::codegen
