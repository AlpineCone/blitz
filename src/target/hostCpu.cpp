// Asks the processor and the operating system which features this machine has.

#include "blitz/target/cpuFeatures.hpp"

#include <array>
#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#define BLITZ_HOST_X86 1
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#define BLITZ_HOST_ARM 1
#if defined(__linux__)
#include <sys/auxv.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#elif defined(_WIN32)
#include <windows.h>
#endif
#endif

namespace blitz
{
namespace
{

using enum CpuFeature;

#if defined(BLITZ_HOST_X86)

enum class Register : std::uint8_t
{
    Eax,
    Ebx,
    Ecx,
    Edx
};
using Registers = std::array<std::uint32_t, 4>;

Registers cpuid(std::uint32_t leaf, std::uint32_t subleaf)
{
    Registers registers = {};
#ifdef _MSC_VER
    int values[4];
    __cpuidex(values, static_cast<int>(leaf), static_cast<int>(subleaf));
    for (std::size_t index = 0; index < registers.size(); ++index)
    {
        registers[index] = static_cast<std::uint32_t>(values[index]);
    }
#else
    __cpuid_count(leaf, subleaf, registers[0], registers[1], registers[2], registers[3]);
#endif
    return registers;
}

// Which register groups the operating system saves when it switches threads.
std::uint64_t enabledRegisterStates()
{
#ifdef _MSC_VER
    return _xgetbv(0);
#else
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    __asm__("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
    return (std::uint64_t{high} << 32) | low;
#endif
}

// Features beyond SSE only work if the operating system preserves their registers.
enum class NeedsState : std::uint8_t
{
    Nothing,
    Avx,
    Avx512,
    Amx
};

struct FeatureBit
{
    CpuFeature feature;
    std::uint32_t leaf;
    std::uint32_t subleaf;
    Register location;
    std::uint8_t bit;
    NeedsState state = NeedsState::Nothing;
};

constexpr std::uint32_t ExtendedLeaf = 0x80000001;

constexpr FeatureBit FeatureBits[] = {
    {Sse3, 1, 0, Register::Ecx, 0},
    {Pclmulqdq, 1, 0, Register::Ecx, 1},
    {Ssse3, 1, 0, Register::Ecx, 9},
    {Fma, 1, 0, Register::Ecx, 12, NeedsState::Avx},
    {Cmpxchg16b, 1, 0, Register::Ecx, 13},
    {Sse41, 1, 0, Register::Ecx, 19},
    {Sse42, 1, 0, Register::Ecx, 20},
    {Movbe, 1, 0, Register::Ecx, 22},
    {Popcnt, 1, 0, Register::Ecx, 23},
    {Aes, 1, 0, Register::Ecx, 25},
    {Avx, 1, 0, Register::Ecx, 28, NeedsState::Avx},
    {F16c, 1, 0, Register::Ecx, 29, NeedsState::Avx},
    {Rdrand, 1, 0, Register::Ecx, 30},
    {Bmi1, 7, 0, Register::Ebx, 3},
    {Avx2, 7, 0, Register::Ebx, 5, NeedsState::Avx},
    {Bmi2, 7, 0, Register::Ebx, 8},
    {FastRepMovsb, 7, 0, Register::Ebx, 9},
    {Avx512F, 7, 0, Register::Ebx, 16, NeedsState::Avx512},
    {Avx512DQ, 7, 0, Register::Ebx, 17, NeedsState::Avx512},
    {Rdseed, 7, 0, Register::Ebx, 18},
    {Adx, 7, 0, Register::Ebx, 19},
    {Avx512Ifma, 7, 0, Register::Ebx, 21, NeedsState::Avx512},
    {ClflushOpt, 7, 0, Register::Ebx, 23},
    {Clwb, 7, 0, Register::Ebx, 24},
    {Avx512CD, 7, 0, Register::Ebx, 28, NeedsState::Avx512},
    {Sha, 7, 0, Register::Ebx, 29},
    {Avx512BW, 7, 0, Register::Ebx, 30, NeedsState::Avx512},
    {Avx512VL, 7, 0, Register::Ebx, 31, NeedsState::Avx512},
    {Avx512Vbmi, 7, 0, Register::Ecx, 1, NeedsState::Avx512},
    {Avx512Vbmi2, 7, 0, Register::Ecx, 6, NeedsState::Avx512},
    {ShadowStack, 7, 0, Register::Ecx, 7},
    {Gfni, 7, 0, Register::Ecx, 8},
    {Vaes, 7, 0, Register::Ecx, 9, NeedsState::Avx},
    {Vpclmulqdq, 7, 0, Register::Ecx, 10, NeedsState::Avx},
    {Avx512Vnni, 7, 0, Register::Ecx, 11, NeedsState::Avx512},
    {Avx512BitAlg, 7, 0, Register::Ecx, 12, NeedsState::Avx512},
    {Avx512VPopcntDQ, 7, 0, Register::Ecx, 14, NeedsState::Avx512},
    {FastShortRepMov, 7, 0, Register::Edx, 4},
    {AmxBF16, 7, 0, Register::Edx, 22, NeedsState::Amx},
    {Avx512FP16, 7, 0, Register::Edx, 23, NeedsState::Avx512},
    {AmxTile, 7, 0, Register::Edx, 24, NeedsState::Amx},
    {AmxInt8, 7, 0, Register::Edx, 25, NeedsState::Amx},
    {AvxVnni, 7, 1, Register::Eax, 4, NeedsState::Avx},
    {Avx512BF16, 7, 1, Register::Eax, 5, NeedsState::Avx512},
    {AvxIfma, 7, 1, Register::Eax, 23, NeedsState::Avx},
    {LahfSahf, ExtendedLeaf, 0, Register::Ecx, 0},
    {Lzcnt, ExtendedLeaf, 0, Register::Ecx, 5},
    {Prefetchw, ExtendedLeaf, 0, Register::Ecx, 8},
};

bool hasLeaf(std::uint32_t leaf, std::uint32_t subleaf)
{
    const std::uint32_t range = leaf & 0x80000000;
    return leaf <= cpuid(range, 0)[0] && (subleaf == 0 || subleaf <= cpuid(leaf, 0)[0]);
}

void detect(CpuFeatures& features)
{
    const std::uint32_t leafOne = cpuid(1, 0)[static_cast<std::size_t>(Register::Ecx)];
    const bool canReadStates = ((leafOne >> 27) & 1) != 0;
    const std::uint64_t states = canReadStates ? enabledRegisterStates() : 0;
    const auto isEnabled = [&](NeedsState need)
    {
        constexpr std::uint64_t avx = 0x6;
        constexpr std::uint64_t avx512 = avx | 0xe0;
        constexpr std::uint64_t amx = 0x60000;
        switch (need)
        {
        case NeedsState::Nothing:
            return true;
        case NeedsState::Avx:
            return (states & avx) == avx;
        case NeedsState::Avx512:
            return (states & avx512) == avx512;
        case NeedsState::Amx:
            return (states & amx) == amx;
        }
        return false;
    };

    std::uint32_t leaf = 0;
    std::uint32_t subleaf = 0;
    Registers registers = {};
    for (const FeatureBit& item : FeatureBits)
    {
        if (item.leaf != leaf || item.subleaf != subleaf)
        {
            leaf = item.leaf;
            subleaf = item.subleaf;
            registers = hasLeaf(leaf, subleaf) ? cpuid(leaf, subleaf) : Registers{};
        }
        const std::uint32_t value = registers[static_cast<std::size_t>(item.location)];
        if (((value >> item.bit) & 1) != 0 && isEnabled(item.state))
        {
            features.add(item.feature);
        }
    }
}

#elif defined(BLITZ_HOST_ARM) && defined(__linux__)

// Bit numbers from the kernel's arch/arm64/include/uapi/asm/hwcap.h.
struct FeatureBit
{
    CpuFeature feature;
    std::uint8_t bit;
};

constexpr FeatureBit FirstWord[] = {
    {ArmAes, 3},
    {Sha2, 6},
    {Crc32, 7},
    {Lse, 8},
    {FullFP16, 10},
    {Rdm, 12},
    {JsConversion, 13},
    {ComplexNumbers, 14},
    {Rcpc, 15},
    {Sha3, 17},
    {Sm4, 19},
    {DotProd, 20},
    {Sve, 22},
    {FP16Fml, 23},
    {DataIndependentTiming, 24},
    {Lse2, 25},
    {RcpcImmediate, 26},
    {FlagManipulation, 27},
    {SpeculativeStoreBypass, 28},
    {SpeculationBarrier, 29},
    {PointerAuth, 30},
};

constexpr FeatureBit SecondWord[] = {
    {Sve2, 1},
    {I8mm, 13},
    {BF16, 14},
    {BranchTargets, 17},
    {MemoryTagging, 18},
    {Sme, 23},
    {CommonShortSequences, 34},
    {Sme2, 37},
    {MemoryCopy, 43},
    {Lse128, 47},
};

void detect(CpuFeatures& features)
{
    const std::uint64_t first = getauxval(AT_HWCAP);
    const std::uint64_t second = getauxval(AT_HWCAP2);
    for (const FeatureBit& item : FirstWord)
    {
        if (((first >> item.bit) & 1) != 0)
        {
            features.add(item.feature);
        }
    }
    for (const FeatureBit& item : SecondWord)
    {
        if (((second >> item.bit) & 1) != 0)
        {
            features.add(item.feature);
        }
    }
}

#elif defined(BLITZ_HOST_ARM) && defined(__APPLE__)

struct FeatureKey
{
    CpuFeature feature;
    const char* key;
};

constexpr FeatureKey FeatureKeys[] = {
    {Crc32, "hw.optional.armv8_crc32"},
    {Lse, "hw.optional.arm.FEAT_LSE"},
    {Rdm, "hw.optional.arm.FEAT_RDM"},
    {DotProd, "hw.optional.arm.FEAT_DotProd"},
    {FullFP16, "hw.optional.arm.FEAT_FP16"},
    {FP16Fml, "hw.optional.arm.FEAT_FHM"},
    {ArmAes, "hw.optional.arm.FEAT_AES"},
    {Sha2, "hw.optional.arm.FEAT_SHA256"},
    {Sha3, "hw.optional.arm.FEAT_SHA3"},
    {Rcpc, "hw.optional.arm.FEAT_LRCPC"},
    {RcpcImmediate, "hw.optional.arm.FEAT_LRCPC2"},
    {Lse2, "hw.optional.arm.FEAT_LSE2"},
    {JsConversion, "hw.optional.arm.FEAT_JSCVT"},
    {ComplexNumbers, "hw.optional.arm.FEAT_FCMA"},
    {PointerAuth, "hw.optional.arm.FEAT_PAuth"},
    {FlagManipulation, "hw.optional.arm.FEAT_FlagM"},
    {BranchTargets, "hw.optional.arm.FEAT_BTI"},
    {BF16, "hw.optional.arm.FEAT_BF16"},
    {I8mm, "hw.optional.arm.FEAT_I8MM"},
    {Sme, "hw.optional.arm.FEAT_SME"},
    {Sme2, "hw.optional.arm.FEAT_SME2"},
    {SpeculationBarrier, "hw.optional.arm.FEAT_SB"},
    {SpeculativeStoreBypass, "hw.optional.arm.FEAT_SSBS"},
    {DataIndependentTiming, "hw.optional.arm.FEAT_DIT"},
};

void detect(CpuFeatures& features)
{
    for (const FeatureKey& item : FeatureKeys)
    {
        int value = 0;
        std::size_t size = sizeof(value);
        if (sysctlbyname(item.key, &value, &size, nullptr, 0) == 0 && value != 0)
        {
            features.add(item.feature);
        }
    }
}

#elif defined(BLITZ_HOST_ARM) && defined(_WIN32)

void detect(CpuFeatures& features)
{
    const auto addIf = [&](DWORD processorFeature, std::initializer_list<CpuFeature> added)
    {
        if (IsProcessorFeaturePresent(processorFeature) != 0)
        {
            for (const CpuFeature feature : added)
            {
                features.add(feature);
            }
        }
    };
    addIf(PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE, {ArmAes, Sha2});
    addIf(PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE, {Crc32});
    addIf(PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE, {Lse});
    addIf(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE, {DotProd});
    addIf(PF_ARM_V83_JSCVT_INSTRUCTIONS_AVAILABLE, {JsConversion});
    addIf(PF_ARM_V83_LRCPC_INSTRUCTIONS_AVAILABLE, {Rcpc});
}

#else

void detect(CpuFeatures& /*features*/) {}

#endif

} // namespace

CpuFeatures CpuFeatures::host()
{
    static const CpuFeatures detected = []
    {
        CpuFeatures features(Target::host().arch);
        detect(features);
        return features;
    }();
    return detected;
}

} // namespace blitz
