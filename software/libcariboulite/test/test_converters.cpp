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

// Software reference model of firmware/smi_ctrl.v + firmware/top.v TX framing
// Verifies the exact 4-byte SMI wire format (SOF, TXC, I[12:0], Q[12:0]), clamping,
// HiF Region 1 invert_iq swap, and TX_IDLE_WORD (TXC=0 PA ramp-down).
static void pack_smi_tx_sample(int32_t i_in, int32_t q_in, bool swap_iq, bool txc, uint8_t dst[4])
{
    int32_t ii = swap_iq ? q_in : i_in;
    int32_t qq = swap_iq ? i_in : q_in;
    if (ii > 4095) ii = 4095;
    else if (ii < -4096) ii = -4096;
    if (qq > 4095) qq = 4095;
    else if (qq < -4096) qq = -4096;

    uint32_t ui = static_cast<uint32_t>(ii & 0x1FFF);
    uint32_t uq = static_cast<uint32_t>(qq & 0x1FFF);

    dst[0] = static_cast<uint8_t>((txc ? 0xC0u : 0x80u) | ((ui >> 8) & 0x1Fu));
    dst[1] = static_cast<uint8_t>((ui >> 1) & 0x7Fu);
    dst[2] = static_cast<uint8_t>(((ui & 0x01u) << 6) | ((uq >> 7) & 0x3Fu));
    dst[3] = static_cast<uint8_t>(uq & 0x7Fu);
}

static uint32_t fpga_smi_ctrl_reconstruct(const uint8_t b[4])
{
    // Mirrors firmware/smi_ctrl.v lines 195-230 + firmware/top.v line 470 exactly
    check((b[0] & 0x80u) != 0, "SMI TX Byte 0 missing SOF (MSB=1)");
    check((b[1] & 0x80u) == 0 && (b[2] & 0x80u) == 0 && (b[3] & 0x80u) == 0,
          "SMI TX payload byte 1..3 has MSB=1 (would falsely trigger SOF resync!)");

    uint32_t txc   = (b[0] >> 6) & 0x01u;
    uint32_t stage = ((static_cast<uint32_t>(b[0] & 0x1Fu)) << 15) |
                     ((static_cast<uint32_t>(b[1] & 0x7Fu)) << 8)  |
                     ((static_cast<uint32_t>((b[2] >> 6) & 0x01u)) << 7) |
                     (txc << 6) |
                     (static_cast<uint32_t>(b[2] & 0x3Fu));
    uint32_t packed28 = (stage << 8) | ((static_cast<uint32_t>(b[3] & 0x7Fu)) << 1);
    return (2u << 30) | (((packed28 >> 14) & 0x3FFFu) << 16) |
           (1u << 14) | (packed28 & 0x3FFFu);
}

static void test_tx_smi_framing_and_invert_iq()
{
    // 1. Verify lb_frame exact equivalence: I=+513 (0x0201), TXC=1, Q=-2012 (0x1824) -> 0x84037048
    uint8_t lb_bytes[4];
    pack_smi_tx_sample(513, -2012, false, true, lb_bytes);
    check(fpga_smi_ctrl_reconstruct(lb_bytes) == 0x84037048u,
          "SMI TX framing mismatch against lvds_tx lb_frame (0x84037048)");

    // 2. Verify TX_IDLE_WORD (0x00000080 -> bytes 80 00 00 00) decodes to I=0, TXC=0, Q=0 (0x80004000)
    uint8_t idle_bytes[4] = {0x80, 0x00, 0x00, 0x00};
    check(fpga_smi_ctrl_reconstruct(idle_bytes) == 0x80004000u,
          "TX_IDLE_WORD does not decode to AT86RF215 TXC=0 idle frame 0x80004000");

    // 3. Exhaustive 13-bit signed sweep [-4096, 4095] with both normal and swap_iq=true
    for (int swap = 0; swap < 2; ++swap)
    {
        for (int32_t v = -4096; v <= 4095; ++v)
        {
            int32_t qv = -1 - v; // spans [+4095 .. -4096]
            uint8_t b[4];
            pack_smi_tx_sample(v, qv, swap != 0, true, b);
            uint32_t word = fpga_smi_ctrl_reconstruct(b);

            int16_t dec_i = static_cast<int16_t>((word >> 17) & 0x1FFF);
            int16_t dec_q = static_cast<int16_t>((word >> 1) & 0x1FFF);
            if (dec_i >= 0x1000) dec_i -= 0x2000;
            if (dec_q >= 0x1000) dec_q -= 0x2000;
            int16_t exp_i = static_cast<int16_t>(swap ? qv : v);
            int16_t exp_q = static_cast<int16_t>(swap ? v : qv);
            if (dec_i != exp_i || dec_q != exp_q || ((word >> 16) & 1u) != 1u ||
                (word & 0xC000C001u) != 0x80004000u)
            {
                check(false, "Exhaustive 13-bit SMI TX framing round-trip failed");
                break;
            }
        }
    }

    // 4. Out-of-range saturation clamping
    uint8_t clamp_b[4];
    pack_smi_tx_sample(10000, -10000, false, true, clamp_b);
    uint32_t cw = fpga_smi_ctrl_reconstruct(clamp_b);
    int16_t ci = static_cast<int16_t>((cw >> 17) & 0x1FFF); if (ci >= 0x1000) ci -= 0x2000;
    int16_t cq = static_cast<int16_t>((cw >> 1) & 0x1FFF);  if (cq >= 0x1000) cq -= 0x2000;
    check(ci == 4095 && cq == -4096, "SMI TX clamping saturation failed");

    std::printf("[PASS] test_tx_smi_framing_and_invert_iq (16384 13-bit vectors)\n");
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
    test_tx_smi_framing_and_invert_iq();

    if (g_failures > 0)
    {
        std::fprintf(stderr, "FAILED with %d errors\n", g_failures);
        return 1;
    }
    std::printf("ALL CONVERTER UNIT TESTS PASSED\n");
    return 0;
}
