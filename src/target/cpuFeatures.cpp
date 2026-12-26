#include "blitz/target/cpuFeatures.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <initializer_list>

namespace blitz
{
namespace
{

using enum CpuFeature;

struct FeatureInfo
{
    CpuFeature feature;
    Arch arch;
    std::string_view name;
    std::array<CpuFeature, 3> needs = {Count, Count, Count}; // `Count` marks an unused place.
};

constexpr FeatureInfo x86(CpuFeature feature, std::string_view name, CpuFeature first = Count,
                          CpuFeature second = Count, CpuFeature third = Count)
{
    return {feature, Arch::X86_64, name, {first, second, third}};
}

constexpr FeatureInfo arm(CpuFeature feature, std::string_view name, CpuFeature first = Count,
                          CpuFeature second = Count, CpuFeature third = Count)
{
    return {feature, Arch::AArch64, name, {first, second, third}};
}

// In the order of the enum. Each feature lists only its direct needs, all of which come earlier.
constexpr FeatureInfo Features[] = {
    x86(Cmpxchg16b, "cx16"),
    x86(LahfSahf, "sahf"),
    x86(Popcnt, "popcnt"),
    x86(Sse3, "sse3"),
    x86(Ssse3, "ssse3", Sse3),
    x86(Sse41, "sse4.1", Ssse3),
    x86(Sse42, "sse4.2", Sse41),
    x86(Avx, "avx", Sse42),
    x86(Avx2, "avx2", Avx),
    x86(Bmi1, "bmi"),
    x86(Bmi2, "bmi2"),
    x86(F16c, "f16c", Avx),
    x86(Fma, "fma", Avx),
    x86(Lzcnt, "lzcnt"),
    x86(Movbe, "movbe"),
    x86(Avx512F, "avx512f", Avx2, F16c, Fma),
    x86(Avx512BW, "avx512bw", Avx512F),
    x86(Avx512CD, "avx512cd", Avx512F),
    x86(Avx512DQ, "avx512dq", Avx512F),
    x86(Avx512VL, "avx512vl", Avx512F),
    x86(Avx512Ifma, "avx512ifma", Avx512F),
    x86(Avx512Vbmi, "avx512vbmi", Avx512BW),
    x86(Avx512Vbmi2, "avx512vbmi2", Avx512BW),
    x86(Avx512Vnni, "avx512vnni", Avx512F),
    x86(Avx512BitAlg, "avx512bitalg", Avx512BW),
    x86(Avx512VPopcntDQ, "avx512vpopcntdq", Avx512F),
    x86(Avx512BF16, "avx512bf16", Avx512BW),
    x86(Avx512FP16, "avx512fp16", Avx512BW, Avx512DQ, Avx512VL),
    x86(AvxVnni, "avxvnni", Avx2),
    x86(AvxIfma, "avxifma", Avx2),
    x86(Aes, "aes"),
    x86(Pclmulqdq, "pclmul"),
    x86(Vaes, "vaes", Avx, Aes),
    x86(Vpclmulqdq, "vpclmulqdq", Avx, Pclmulqdq),
    x86(Gfni, "gfni"),
    x86(Sha, "sha"),
    x86(Adx, "adx"),
    x86(Rdrand, "rdrnd"),
    x86(Rdseed, "rdseed"),
    x86(ClflushOpt, "clflushopt"),
    x86(Clwb, "clwb"),
    x86(Prefetchw, "prfchw"),
    x86(FastRepMovsb, "erms"),
    x86(FastShortRepMov, "fsrm", FastRepMovsb),
    x86(ShadowStack, "shstk"),
    x86(AmxTile, "amx-tile"),
    x86(AmxInt8, "amx-int8", AmxTile),
    x86(AmxBF16, "amx-bf16", AmxTile),
    arm(Crc32, "crc"),
    arm(Lse, "lse"),
    arm(Rdm, "rdm"),
    arm(DotProd, "dotprod"),
    arm(FullFP16, "fp16"),
    arm(FP16Fml, "fp16fml", FullFP16),
    arm(ArmAes, "aes"),
    arm(Sha2, "sha2"),
    arm(Sha3, "sha3", Sha2),
    arm(Sm4, "sm4"),
    arm(Rcpc, "rcpc"),
    arm(RcpcImmediate, "rcpc2", Rcpc),
    arm(Lse2, "lse2"),
    arm(Lse128, "lse128", Lse),
    arm(JsConversion, "jscvt"),
    arm(ComplexNumbers, "fcma"),
    arm(PointerAuth, "pauth"),
    arm(FlagManipulation, "flagm"),
    arm(BranchTargets, "bti"),
    arm(MemoryTagging, "mte"),
    arm(BF16, "bf16"),
    arm(I8mm, "i8mm"),
    arm(Sve, "sve", FullFP16, ComplexNumbers),
    arm(Sve2, "sve2", Sve),
    arm(Sme, "sme", BF16, ComplexNumbers, FullFP16),
    arm(Sme2, "sme2", Sme),
    arm(SpeculationBarrier, "sb"),
    arm(SpeculativeStoreBypass, "ssbs"),
    arm(DataIndependentTiming, "dit"),
    arm(MemoryCopy, "mops"),
    arm(CommonShortSequences, "cssc"),
};

constexpr bool isWellOrdered()
{
    for (std::size_t index = 0; index < std::size(Features); ++index)
    {
        if (static_cast<std::size_t>(Features[index].feature) != index)
        {
            return false;
        }
        for (const CpuFeature need : Features[index].needs)
        {
            if (need != Count && static_cast<std::size_t>(need) >= index)
            {
                return false;
            }
        }
    }
    return std::size(Features) == static_cast<std::size_t>(Count);
}

static_assert(isWellOrdered(), "the feature table must follow the enum");

struct CpuLevel
{
    Arch arch;
    std::string_view name;
    std::string_view base; // An earlier level that this one extends.
    std::initializer_list<CpuFeature> adds;
};

const CpuLevel Levels[] = {
    {Arch::X86_64, "x86-64", "", {}},
    {Arch::X86_64, "x86-64-v2", "x86-64", {Cmpxchg16b, LahfSahf, Popcnt, Sse42}},
    {Arch::X86_64, "x86-64-v3", "x86-64-v2", {Avx2, Bmi1, Bmi2, F16c, Fma, Lzcnt, Movbe}},
    {Arch::X86_64, "x86-64-v4", "x86-64-v3", {Avx512F, Avx512BW, Avx512CD, Avx512DQ, Avx512VL}},
    {Arch::AArch64, "armv8-a", "", {}},
    {Arch::AArch64, "armv8.1-a", "armv8-a", {Crc32, Lse, Rdm}},
    {Arch::AArch64, "armv8.2-a", "armv8.1-a", {}},
    {Arch::AArch64, "armv8.3-a", "armv8.2-a", {PointerAuth, JsConversion, ComplexNumbers, Rcpc}},
    {Arch::AArch64,
     "armv8.4-a",
     "armv8.3-a",
     {DotProd, FlagManipulation, RcpcImmediate, Lse2, DataIndependentTiming}},
    {Arch::AArch64,
     "armv8.5-a",
     "armv8.4-a",
     {BranchTargets, SpeculationBarrier, SpeculativeStoreBypass}},
    {Arch::AArch64, "armv8.6-a", "armv8.5-a", {BF16, I8mm}},
    {Arch::AArch64, "armv9-a", "armv8.5-a", {Sve2}},
    {Arch::AArch64, "armv9.1-a", "armv9-a", {BF16, I8mm}},
    {Arch::RiscV64, "rv64gc", "", {}},
    {Arch::Wasm32, "mvp", "", {}},
};

bool applyLevel(CpuFeatures& features, std::string_view name)
{
    const auto level = std::ranges::find_if(Levels, [&](const CpuLevel& candidate)
    { return candidate.arch == features.arch() && candidate.name == name; });
    if (level == std::end(Levels))
    {
        return false;
    }
    if (!level->base.empty())
    {
        applyLevel(features, level->base);
    }
    for (const CpuFeature feature : level->adds)
    {
        features.add(feature);
    }
    return true;
}

} // namespace

std::string_view cpuFeatureName(CpuFeature feature)
{
    return Features[static_cast<std::size_t>(feature)].name;
}

Result<CpuFeatures> CpuFeatures::parse(Arch arch, std::string_view text)
{
    CpuFeatures features(arch);
    bool isFirst = true;
    for (std::string_view rest = text; !rest.empty(); isFirst = false)
    {
        const std::size_t comma = rest.find(',');
        std::string_view item = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? "" : rest.substr(comma + 1);

        const bool isAdded = item.starts_with('+');
        if (!isAdded && !item.starts_with('-'))
        {
            if (isFirst && item == "native")
            {
                features = host();
                if (features.arch() != arch)
                {
                    return failure(std::format("'native' is a {} processor, but the target is {}",
                                               archName(features.arch()), archName(arch)));
                }
            }
            else if (!isFirst || !applyLevel(features, item))
            {
                return failure(std::format("unknown {} processor '{}'", archName(arch), item));
            }
            continue;
        }
        item.remove_prefix(1);
        const auto found = std::ranges::find_if(Features, [&](const FeatureInfo& info)
        { return info.arch == arch && info.name == item; });
        if (found == std::end(Features))
        {
            return failure(std::format("unknown {} feature '{}'", archName(arch), item));
        }
        if (isAdded)
        {
            features.add(found->feature);
        }
        else
        {
            features.remove(found->feature);
        }
    }
    return features;
}

void CpuFeatures::add(CpuFeature feature)
{
    const FeatureInfo& info = Features[static_cast<std::size_t>(feature)];
    check(info.arch == processor, "the feature belongs to another processor");
    enabled.set(static_cast<std::size_t>(feature));
    for (const CpuFeature need : info.needs)
    {
        if (need != Count && !has(need))
        {
            add(need);
        }
    }
}

void CpuFeatures::remove(CpuFeature feature)
{
    enabled.reset(static_cast<std::size_t>(feature));
    // Needs come earlier in the table, so one pass finds every dependent feature.
    for (const FeatureInfo& info : Features)
    {
        const bool isBroken = std::ranges::any_of(info.needs, [&](CpuFeature need)
        { return need != Count && info.arch == processor && !has(need); });
        if (isBroken)
        {
            enabled.reset(static_cast<std::size_t>(info.feature));
        }
    }
}

std::string CpuFeatures::toString() const
{
    std::string text;
    for (const FeatureInfo& info : Features)
    {
        if (has(info.feature))
        {
            text += text.empty() ? "" : ",";
            text += info.name;
        }
    }
    return text;
}

} // namespace blitz
