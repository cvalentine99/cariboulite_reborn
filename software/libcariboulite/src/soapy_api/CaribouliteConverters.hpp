#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define CARIBOULITE_HAVE_NEON 1
#else
#define CARIBOULITE_HAVE_NEON 0
#endif

#include "cariboulite_radio.h"

namespace cariboulite_conv {

static constexpr float INV_4096_F = 1.0f / 4096.0f;
static constexpr double INV_4096_D = 1.0 / 4096.0;

inline int16_t clamp13(int32_t v) noexcept
{
    if (v > 4095) return 4095;
    if (v < -4096) return -4096;
    return static_cast<int16_t>(v);
}

// Lightweight 1-pole IIR DC-offset blocker operating on raw 13-bit I/Q samples
struct DcBlocker
{
    float dc_i = 0.0f;
    float dc_q = 0.0f;
    float alpha = 1.0f / 1024.0f;

    void reset() noexcept
    {
        dc_i = 0.0f;
        dc_q = 0.0f;
    }

    void process(cariboulite_sample_complex_int16 *buf, size_t n) noexcept
    {
        float di = dc_i;
        float dq = dc_q;
        const float a = alpha;
        for (size_t k = 0; k < n; ++k)
        {
            const float xi = static_cast<float>(buf[k].i);
            const float xq = static_cast<float>(buf[k].q);
            di += a * (xi - di);
            dq += a * (xq - dq);
            buf[k].i = clamp13(static_cast<int32_t>(std::lrintf(xi - di)));
            buf[k].q = clamp13(static_cast<int32_t>(std::lrintf(xq - dq)));
        }
        dc_i = di;
        dc_q = dq;
    }
};

inline void apply_iq_swap(cariboulite_sample_complex_int16 *buf, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        int16_t tmp = buf[k].i;
        buf[k].i = buf[k].q;
        buf[k].q = tmp;
    }
}

// =========================================================================
// Scalar Reference Converters (RX: raw 13-bit signed [-4096, 4095] -> host)
// =========================================================================

// MSB-aligned CS16: lossless shift left by 3 -> [-32768, 32760], fullScale = 32768.0
inline void raw13_to_cs16_msb_scalar(const cariboulite_sample_complex_int16 *src,
                                     int16_t *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[2 * k]     = static_cast<int16_t>(static_cast<uint16_t>(src[k].i) << 3);
        dst[2 * k + 1] = static_cast<int16_t>(static_cast<uint16_t>(src[k].q) << 3);
    }
}

// Raw 13-bit right-aligned CS16 (legacy compatibility mode: raw13bit=true)
inline void raw13_to_cs16_raw_scalar(const cariboulite_sample_complex_int16 *src,
                                     int16_t *dst, size_t n) noexcept
{
    std::memcpy(dst, src, n * sizeof(cariboulite_sample_complex_int16));
}

// Packed CS12: 3 bytes/sample little-endian (I[7:0], Q[3:0]<<4 | I[11:8], Q[11:4])
inline void raw13_to_cs12_scalar(const cariboulite_sample_complex_int16 *src,
                                 uint8_t *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        // Arithmetic shift right by 1 maps 13-bit [-4096, 4095] -> 12-bit [-2048, 2047]
        const uint16_t i12 = static_cast<uint16_t>(src[k].i >> 1) & 0x0FFFu;
        const uint16_t q12 = static_cast<uint16_t>(src[k].q >> 1) & 0x0FFFu;
        dst[3 * k + 0] = static_cast<uint8_t>(i12 & 0xFFu);
        dst[3 * k + 1] = static_cast<uint8_t>(((i12 >> 8) & 0x0Fu) | ((q12 & 0x0Fu) << 4));
        dst[3 * k + 2] = static_cast<uint8_t>((q12 >> 4) & 0xFFu);
    }
}

// CS8: top 8 bits of 13-bit signed -> [-128, 127]
inline void raw13_to_cs8_scalar(const cariboulite_sample_complex_int16 *src,
                                int8_t *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[2 * k]     = static_cast<int8_t>(src[k].i >> 5);
        dst[2 * k + 1] = static_cast<int8_t>(src[k].q >> 5);
    }
}

// CF32: [-1.0f, +0.99975586f]
inline void raw13_to_cf32_scalar(const cariboulite_sample_complex_int16 *src,
                                 float *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[2 * k]     = static_cast<float>(src[k].i) * INV_4096_F;
        dst[2 * k + 1] = static_cast<float>(src[k].q) * INV_4096_F;
    }
}

// CF64: [-1.0, +0.999755859375]
inline void raw13_to_cf64_scalar(const cariboulite_sample_complex_int16 *src,
                                 double *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[2 * k]     = static_cast<double>(src[k].i) * INV_4096_D;
        dst[2 * k + 1] = static_cast<double>(src[k].q) * INV_4096_D;
    }
}

// =========================================================================
// Accelerated Dispatch Converters (ARM NEON when available, bit-exact)
// =========================================================================

inline void raw13_to_cs16_msb(const cariboulite_sample_complex_int16 *src,
                              int16_t *dst, size_t n) noexcept
{
#if CARIBOULITE_HAVE_NEON
    const int16_t *in = reinterpret_cast<const int16_t *>(src);
    size_t k = 0;
    for (; k + 4 <= n; k += 4)
    {
        int16x8_t v = vld1q_s16(in + 2 * k);
        int16x8_t s = vshlq_n_s16(v, 3);
        vst1q_s16(dst + 2 * k, s);
    }
    if (k < n) raw13_to_cs16_msb_scalar(src + k, dst + 2 * k, n - k);
#else
    raw13_to_cs16_msb_scalar(src, dst, n);
#endif
}

inline void raw13_to_cs16_raw(const cariboulite_sample_complex_int16 *src,
                              int16_t *dst, size_t n) noexcept
{
    raw13_to_cs16_raw_scalar(src, dst, n);
}

inline void raw13_to_cs12(const cariboulite_sample_complex_int16 *src,
                          uint8_t *dst, size_t n) noexcept
{
    raw13_to_cs12_scalar(src, dst, n);
}

inline void raw13_to_cs8(const cariboulite_sample_complex_int16 *src,
                         int8_t *dst, size_t n) noexcept
{
#if CARIBOULITE_HAVE_NEON
    const int16_t *in = reinterpret_cast<const int16_t *>(src);
    size_t k = 0;
    for (; k + 4 <= n; k += 4)
    {
        int16x8_t v = vld1q_s16(in + 2 * k);
        int8x8_t r = vshrn_n_s16(v, 5);
        vst1_s8(dst + 2 * k, r);
    }
    if (k < n) raw13_to_cs8_scalar(src + k, dst + 2 * k, n - k);
#else
    raw13_to_cs8_scalar(src, dst, n);
#endif
}

inline void raw13_to_cf32(const cariboulite_sample_complex_int16 *src,
                          float *dst, size_t n) noexcept
{
#if CARIBOULITE_HAVE_NEON
    const int16_t *in = reinterpret_cast<const int16_t *>(src);
    const float32x4_t scale = vdupq_n_f32(INV_4096_F);
    size_t k = 0;
    for (; k + 4 <= n; k += 4)
    {
        int16x8_t v = vld1q_s16(in + 2 * k);
        int32x4_t lo = vmovl_s16(vget_low_s16(v));
        int32x4_t hi = vmovl_s16(vget_high_s16(v));
        float32x4_t flo = vmulq_f32(vcvtq_f32_s32(lo), scale);
        float32x4_t fhi = vmulq_f32(vcvtq_f32_s32(hi), scale);
        vst1q_f32(dst + 2 * k, flo);
        vst1q_f32(dst + 2 * k + 4, fhi);
    }
    if (k < n) raw13_to_cf32_scalar(src + k, dst + 2 * k, n - k);
#else
    raw13_to_cf32_scalar(src, dst, n);
#endif
}

inline void raw13_to_cf64(const cariboulite_sample_complex_int16 *src,
                          double *dst, size_t n) noexcept
{
    raw13_to_cf64_scalar(src, dst, n);
}

// =========================================================================
// TX Host -> Raw 13-bit Signed Converters (clamped to [-4096, 4095])
// =========================================================================

inline void cf32_to_raw13(const float *src, cariboulite_sample_complex_int16 *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        float fi = src[2 * k];
        float fq = src[2 * k + 1];
        int32_t ii = std::isfinite(fi) ? static_cast<int32_t>(std::lrintf(fi * 4096.0f)) : 0;
        int32_t qq = std::isfinite(fq) ? static_cast<int32_t>(std::lrintf(fq * 4096.0f)) : 0;
        dst[k].i = clamp13(ii);
        dst[k].q = clamp13(qq);
    }
}

inline void cf64_to_raw13(const double *src, cariboulite_sample_complex_int16 *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        double fi = src[2 * k];
        double fq = src[2 * k + 1];
        int32_t ii = std::isfinite(fi) ? static_cast<int32_t>(std::llround(fi * 4096.0)) : 0;
        int32_t qq = std::isfinite(fq) ? static_cast<int32_t>(std::llround(fq * 4096.0)) : 0;
        dst[k].i = clamp13(ii);
        dst[k].q = clamp13(qq);
    }
}

inline void cs16_msb_to_raw13(const int16_t *src, cariboulite_sample_complex_int16 *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[k].i = clamp13(src[2 * k] >> 3);
        dst[k].q = clamp13(src[2 * k + 1] >> 3);
    }
}

inline void cs8_to_raw13(const int8_t *src, cariboulite_sample_complex_int16 *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        dst[k].i = clamp13(static_cast<int32_t>(src[2 * k]) * 32);
        dst[k].q = clamp13(static_cast<int32_t>(src[2 * k + 1]) * 32);
    }
}

inline void cs12_to_raw13(const uint8_t *src, cariboulite_sample_complex_int16 *dst, size_t n) noexcept
{
    for (size_t k = 0; k < n; ++k)
    {
        const uint8_t b0 = src[3 * k + 0];
        const uint8_t b1 = src[3 * k + 1];
        const uint8_t b2 = src[3 * k + 2];
        int16_t i12 = static_cast<int16_t>(static_cast<uint16_t>(b0) | (static_cast<uint16_t>(b1 & 0x0Fu) << 8));
        int16_t q12 = static_cast<int16_t>(static_cast<uint16_t>(b1 >> 4) | (static_cast<uint16_t>(b2) << 4));
        if (i12 & 0x0800) i12 = static_cast<int16_t>(i12 | 0xF000);
        if (q12 & 0x0800) q12 = static_cast<int16_t>(q12 | 0xF000);
        dst[k].i = clamp13(static_cast<int32_t>(i12) * 2);
        dst[k].q = clamp13(static_cast<int32_t>(q12) * 2);
    }
}

} // namespace cariboulite_conv
