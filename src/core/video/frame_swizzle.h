#pragma once

#include <cstddef>
#include <cstdint>

#ifdef _MSC_VER
#define SLIDAL_NOINLINE __declspec(noinline)
#else
#define SLIDAL_NOINLINE __attribute__((noinline))
#endif

namespace slidal::video
{

struct CpuFeatures {
    bool ssse3{false};
    bool avx2{false};
};

[[nodiscard]] CpuFeatures cpu_features();

[[nodiscard]] constexpr std::uint32_t bgra_to_rgba(std::uint32_t pixel)
{
    return (pixel & 0xFF00FF00u) | ((pixel & 0x00FF0000u) >> 16) | ((pixel & 0x000000FFu) << 16);
}

void swizzle_rows_scalar(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                         std::uint32_t width, std::uint32_t height);

void swizzle_rows_ssse3(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                        std::uint32_t width, std::uint32_t height);

void swizzle_rows_avx2(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                       std::uint32_t width, std::uint32_t height);

void swizzle_rows(const unsigned char *src, std::size_t src_pitch, unsigned char *dst,
                  std::uint32_t width, std::uint32_t height);

} // namespace slidal::video
