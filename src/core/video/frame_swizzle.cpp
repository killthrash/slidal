#include "frame_swizzle.h"

#if defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>
#include <intrin.h>
#endif

namespace slidal::video
{

namespace
{

void swizzle_pixel(const unsigned char *src, unsigned char *dst)
{
    dst[0] = src[2];
    dst[1] = src[1];
    dst[2] = src[0];
    dst[3] = src[3];
}

#if defined(_M_X64) || defined(_M_IX86)

CpuFeatures detect_cpu_features()
{
    CpuFeatures features;
    int regs[4]{};

    __cpuid(regs, 0);
    const int max_leaf = regs[0];

    __cpuid(regs, 1);
    features.ssse3 = (regs[2] & (1u << 9)) != 0;
    const bool osxsave = (regs[2] & (1u << 27)) != 0;
    const bool avx = (regs[2] & (1u << 28)) != 0;
    if (!osxsave || !avx || max_leaf < 7)
        return features;

    const std::uint64_t xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6) != 0x6)
        return features;

    __cpuidex(regs, 7, 0);
    features.avx2 = (regs[1] & (1u << 5)) != 0;
    return features;
}

#endif

} // namespace

void swizzle_rows_scalar(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                         std::uint32_t width, std::uint32_t height)
{
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto *line = src + y * src_pitch;
        auto *out = dst + static_cast<std::size_t>(y) * width * 4;
        for (std::uint32_t x = 0; x < width; ++x)
            swizzle_pixel(line + x * 4, out + x * 4);
    }
}

__declspec(noinline) void swizzle_rows_ssse3(const unsigned char *src, std::size_t src_pitch,
                                             unsigned char *dst, std::uint32_t width,
                                             std::uint32_t height)
{
#if defined(_M_X64) || defined(_M_IX86)
    const __m128i mask = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto *line = src + y * src_pitch;
        auto *out = dst + static_cast<std::size_t>(y) * width * 4;
        std::uint32_t x = 0;
        for (; x + 4 <= width; x += 4) {
            const __m128i pixels =
                _mm_loadu_si128(reinterpret_cast<const __m128i *>(line + x * 4));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(out + x * 4),
                             _mm_shuffle_epi8(pixels, mask));
        }
        for (; x < width; ++x)
            swizzle_pixel(line + x * 4, out + x * 4);
    }
#else
    swizzle_rows_scalar(src, src_pitch, dst, width, height);
#endif
}

__declspec(noinline) void swizzle_rows_avx2(const unsigned char *src, std::size_t src_pitch,
                                            unsigned char *dst, std::uint32_t width,
                                            std::uint32_t height)
{
#if defined(_M_X64) || defined(_M_IX86)
    const __m256i mask =
        _mm256_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15,
                         2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto *line = src + y * src_pitch;
        auto *out = dst + static_cast<std::size_t>(y) * width * 4;
        std::uint32_t x = 0;
        for (; x + 8 <= width; x += 8) {
            const __m256i pixels =
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(line + x * 4));
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(out + x * 4),
                                _mm256_shuffle_epi8(pixels, mask));
        }
        for (; x < width; ++x)
            swizzle_pixel(line + x * 4, out + x * 4);
    }
    _mm256_zeroupper();
#else
    swizzle_rows_scalar(src, src_pitch, dst, width, height);
#endif
}

CpuFeatures cpu_features()
{
#if defined(_M_X64) || defined(_M_IX86)
    static const CpuFeatures features = detect_cpu_features();
    return features;
#else
    return {};
#endif
}

void swizzle_rows(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                  std::uint32_t width, std::uint32_t height)
{
#if defined(_M_X64) || defined(_M_IX86)
    const CpuFeatures features = cpu_features();
    if (features.avx2) {
        swizzle_rows_avx2(src, src_pitch, dst, width, height);
        return;
    }
    if (features.ssse3) {
        swizzle_rows_ssse3(src, src_pitch, dst, width, height);
        return;
    }
#endif
    swizzle_rows_scalar(src, src_pitch, dst, width, height);
}

} // namespace slidal::video
