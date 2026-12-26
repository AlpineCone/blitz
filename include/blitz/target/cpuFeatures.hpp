#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/target/target.hpp"

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace blitz
{

// Optional processor abilities that code generation can use. The names shown to users are in
// cpuFeatures.cpp.
enum class CpuFeature : std::uint8_t
{
    // x86-64
    Cmpxchg16b,
    LahfSahf,
    Popcnt,
    Sse3,
    Ssse3,
    Sse41,
    Sse42,
    Avx,
    Avx2,
    Bmi1,
    Bmi2,
    F16c,
    Fma,
    Lzcnt,
    Movbe,
    Avx512F,
    Avx512BW,
    Avx512CD,
    Avx512DQ,
    Avx512VL,
    Avx512Ifma,
    Avx512Vbmi,
    Avx512Vbmi2,
    Avx512Vnni,
    Avx512BitAlg,
    Avx512VPopcntDQ,
    Avx512BF16,
    Avx512FP16,
    AvxVnni,
    AvxIfma,
    Aes,
    Pclmulqdq,
    Vaes,
    Vpclmulqdq,
    Gfni,
    Sha,
    Adx,
    Rdrand,
    Rdseed,
    ClflushOpt,
    Clwb,
    Prefetchw,
    FastRepMovsb,
    FastShortRepMov,
    ShadowStack,
    AmxTile,
    AmxInt8,
    AmxBF16,

    // AArch64
    Crc32,
    Lse,
    Rdm,
    DotProd,
    FullFP16,
    FP16Fml,
    ArmAes,
    Sha2,
    Sha3,
    Sm4,
    Rcpc,
    RcpcImmediate,
    Lse2,
    Lse128,
    JsConversion,
    ComplexNumbers,
    PointerAuth,
    FlagManipulation,
    BranchTargets,
    MemoryTagging,
    BF16,
    I8mm,
    Sve,
    Sve2,
    Sme,
    Sme2,
    SpeculationBarrier,
    SpeculativeStoreBypass,
    DataIndependentTiming,
    MemoryCopy,
    CommonShortSequences,

    Count,
};

// The set of features a processor has. Adding a feature adds everything it depends on, and
// removing one removes everything that depends on it.
class CpuFeatures
{
public:
    // The features every processor of this architecture has.
    explicit CpuFeatures(Arch baseline) : processor(baseline) {}

    // Reads a processor level and changes to it, such as `x86-64-v3,+aes,-fma`, or `native` for
    // the host processor. An empty text means the baseline.
    static Result<CpuFeatures> parse(Arch arch, std::string_view text);
    // The features of the processor running this program, if the operating system allows them.
    static CpuFeatures host();

    [[nodiscard]] Arch arch() const { return processor; }

    [[nodiscard]] bool has(CpuFeature feature) const
    {
        return enabled.test(static_cast<std::size_t>(feature));
    }

    // True if this processor can run code built for the other one.
    [[nodiscard]] bool includes(const CpuFeatures& other) const
    {
        return processor == other.processor && (other.enabled & ~enabled).none();
    }

    void add(CpuFeature feature);
    void remove(CpuFeature feature);

    // The names of all features, separated by commas.
    [[nodiscard]] std::string toString() const;

    friend bool operator==(const CpuFeatures&, const CpuFeatures&) = default;

private:
    static constexpr std::size_t featureCount = static_cast<std::size_t>(CpuFeature::Count);

    Arch processor;
    std::bitset<featureCount> enabled;
};

[[nodiscard]] std::string_view cpuFeatureName(CpuFeature feature);

} // namespace blitz
