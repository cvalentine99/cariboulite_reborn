// Unit tests for CaribouLite sample format converters (ARM NEON vs scalar equivalence,
// CS12 bit packing, TX saturation clamping, DC blocker, and I/Q swap).
// Supports --leak-control to verify ASan/LSan positive-control detection.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include "soapy_api/CaribouliteConverters.hpp"

using namespace cariboulite_conv;

static int g_failures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "[FAIL] %s\n", msg);
        g_failures++;
    }
}

static void test_all_13bit_values_neon_vs_scalar()
{
    // Test every single valid 13-bit signed integer [-4096, 4095] across multiple tail sizes
    const size_t sizes[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 1023, 8192};

    for (size_t n : sizes)
    {
        std::vector<cariboulite_sample_complex_int16> src(n);
        for (size_t k = 0; k < n; ++k)
        {
            int16_t vi = static_cast<int16_t>(-4096 + static_cast<int>((k * 17) % 8192));
            int16_t vq = static_cast<int16_t>(4095 - static_cast<int>((k * 31) % 8192));
            src[k].i = vi;
            src[k].q = vq;
        }

        // 1. CS16 MSB-aligned: NEON vs scalar bit-exact
        std::vector<int16_t> cs16_a(2 * n), cs16_b(2 * n);
        raw13_to_cs16_msb(src.data(), cs16_a.data(), n);
        raw13_to_cs16_msb_scalar(src.data(), cs16_b.data(), n);
        check(cs16_a == cs16_b, "CS16 MSB NEON != scalar");
        for (size_t k = 0; k < n; ++k)
        {
            check((cs16_a[2 * k] & 0x7) == 0 && (cs16_a[2 * k + 1] & 0x7) == 0,
                  "CS16 MSB low 3 bits non-zero");
            check((cs16_a[2 * k] >> 3) == src[k].i && (cs16_a[2 * k + 1] >> 3) == src[k].q,
                  "CS16 MSB shift round-trip mismatch");
        }

        // 2. CS8: NEON vs scalar bit-exact
        std::vector<int8_t> cs8_a(2 * n), cs8_b(2 * n);
        raw13_to_cs8(src.data(), cs8_a.data(), n);
        raw13_to_cs8_scalar(src.data(), cs8_b.data(), n);
        check(cs8_a == cs8_b, "CS8 NEON != scalar");

        // 3. CF32: NEON vs scalar bit-exact IEEE-754
        std::vector<float> cf32_a(2 * n), cf32_b(2 * n);
        raw13_to_cf32(src.data(), cf32_a.data(), n);
        raw13_to_cf32_scalar(src.data(), cf32_b.data(), n);
        check(cf32_a.size() == cf32_b.size() &&
              (n == 0 || std::memcmp(cf32_a.data(), cf32_b.data(), 2 * n * sizeof(float)) == 0),
              "CF32 NEON != scalar bit-exact");

        // 4. CS12 pack & unpack round-trip within 1 LSB (13-bit -> 12-bit -> 13-bit)
        std::vector<uint8_t> cs12(3 * n);
        std::vector<cariboulite_sample_complex_int16> rt(n);
        raw13_to_cs12(src.data(), cs12.data(), n);
        cs12_to_raw13(cs12.data(), rt.data(), n);
        for (size_t k = 0; k < n; ++k)
        {
            int16_t exp_i = static_cast<int16_t>((src[k].i >> 1) * 2);
            int16_t exp_q = static_cast<int16_t>((src[k].q >> 1) * 2);
            if (rt[k].i != exp_i || rt[k].q != exp_q)
            {
                check(false, "CS12 round-trip mismatch");
                break;
            }
        }
    }
    std::printf("[PASS] test_all_13bit_values_neon_vs_scalar (NEON=%d)\n", CARIBOULITE_HAVE_NEON);
}

static void test_tx_clamping_and_extremes()
{
    const float f_in[12] = {
        -2.5f, -1.0f,
         1.0f,  2.5f,
         0.0f,  0.5f,
        -0.5f,  0.99975586f,
         std::numeric_limits<float>::quiet_NaN(),
         std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
         0.25f
    };
    cariboulite_sample_complex_int16 out[6];
    cf32_to_raw13(f_in, out, 6);

    check(out[0].i == -4096 && out[0].q == -4096, "CF32 negative clamp");
    check(out[1].i ==  4095 && out[1].q ==  4095, "CF32 positive +1.0 clamp (must not wrap!)");
    check(out[2].i ==     0 && out[2].q ==  2048, "CF32 0.0 / 0.5 exact");
    check(out[3].i == -2048 && out[3].q ==  4095, "CF32 -0.5 / +0.99976 exact");
    check(out[4].i ==     0 && out[4].q ==     0, "CF32 NaN/Inf sanitized to 0");
    check(out[5].i ==     0 && out[5].q ==  1024, "CF32 -Inf/0.25 exact");

    const double d_in[4] = {-1.5, 1.0, 1.5, -1.0};
    cariboulite_sample_complex_int16 dout[2];
    cf64_to_raw13(d_in, dout, 2);
    check(dout[0].i == -4096 && dout[0].q == 4095, "CF64 clamp bounds");
    check(dout[1].i ==  4095 && dout[1].q == -4096, "CF64 clamp bounds 2");

    std::printf("[PASS] test_tx_clamping_and_extremes\n");
}

static void test_dc_blocker_and_iq_swap()
{
    const size_t N = 16384;
    std::vector<cariboulite_sample_complex_int16> buf(N);
    const double two_pi = 6.28318530717958647692;
    for (size_t k = 0; k < N; ++k)
    {
        // Constant DC offset (+600, -450) + AC tone at Fs/16 amplitude 1000
        double ph = two_pi * static_cast<double>(k) / 16.0;
        buf[k].i = clamp13(600 + static_cast<int32_t>(std::lrint(1000.0 * std::cos(ph))));
        buf[k].q = clamp13(-450 + static_cast<int32_t>(std::lrint(1000.0 * std::sin(ph))));
    }

    DcBlocker blk;
    blk.process(buf.data(), N);

    // Measure residual DC and AC RMS over final 4096 samples (after settling)
    double sum_i = 0.0, sum_q = 0.0, sum_p = 0.0;
    for (size_t k = N - 4096; k < N; ++k)
    {
        sum_i += buf[k].i;
        sum_q += buf[k].q;
        sum_p += static_cast<double>(buf[k].i) * buf[k].i + static_cast<double>(buf[k].q) * buf[k].q;
    }
    double dc_i = sum_i / 4096.0;
    double dc_q = sum_q / 4096.0;
    double ac_rms = std::sqrt(sum_p / 4096.0);

    check(std::fabs(dc_i) < 10.0 && std::fabs(dc_q) < 10.0, "DC blocker residual DC too large");
    check(ac_rms > 950.0 && ac_rms < 1050.0, "DC blocker distorted AC tone amplitude");

    // Test I/Q swap involution
    auto copy = buf;
    apply_iq_swap(buf.data(), N);
    check(buf[100].i == copy[100].q && buf[100].q == copy[100].i, "apply_iq_swap failed");
    apply_iq_swap(buf.data(), N);
    check(std::memcmp(buf.data(), copy.data(), N * sizeof(cariboulite_sample_complex_int16)) == 0,
          "apply_iq_swap double application not identity");

    std::printf("[PASS] test_dc_blocker_and_iq_swap (residual dc=%.2f,%.2f ac_rms=%.1f)\n",
                dc_i, dc_q, ac_rms);
}

int main(int argc, char **argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--leak-control") == 0)
    {
        // Deliberate 64-byte leak to prove ASan/LSan positive-control detection fires.
        volatile char *leaked = static_cast<char *>(std::malloc(64));
        if (leaked) leaked[0] = 42;
        std::printf("[CONTROL] Deliberate 64-byte leak injected\n");
        return 0;
    }

    test_all_13bit_values_neon_vs_scalar();
    test_tx_clamping_and_extremes();
    test_dc_blocker_and_iq_swap();

    if (g_failures > 0)
    {
        std::fprintf(stderr, "FAILED with %d errors\n", g_failures);
        return 1;
    }
    std::printf("ALL CONVERTER UNIT TESTS PASSED\n");
    return 0;
}
