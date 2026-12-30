// Zero-RF Hardware Digital Loopback Test for CaribouLite Pi 5 I/Q TX
//
// Verifies bit-exact end-to-end sample delivery through:
//   Pi 5 RP1 PIO TX (cyclic output DMA) -> GPIO 8..15 + SWE + WRITE_REQ
//   -> iCE40 smi_ctrl -> tx_fifo (1024x28) -> lvds_tx
//   -> AT86RF215 TXD -> IQIFC0.EXTLB=1 (digital loopback, ZERO RF emitted!)
//   -> AT86RF215 RXD09 -> iCE40 lvds_rx -> rx_fifo (1024x28) -> Pi 5 readback
//
// Also verifies AT86RF215 IQIFC2.SYNC=1 and IQIFC0.SF=0 across 4.0, 2.0, 1.0, and 0.4 MSPS.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cariboulite_setup.h"
#include "cariboulite_config_default.h"

static void build_pattern(caribou_smi_sample_complex_int16 *pat, size_t n)
{
    uint32_t lfsr = 0x1ACEB00Cu;
    for (size_t k = 0; k < n; k++)
    {
        if (k == 0) { pat[k].i = -4096; pat[k].q =  4095; continue; }
        if (k == 1) { pat[k].i =  4095; pat[k].q = -4096; continue; }
        if (k == 2) { pat[k].i =     0; pat[k].q =    -1; continue; }
        if (k == 3) { pat[k].i =     1; pat[k].q =     0; continue; }
        if (k == 4) { pat[k].i =  2047; pat[k].q = -2048; continue; }
        if (k == 5) { pat[k].i = -2048; pat[k].q =  2047; continue; }
        if (k == 6) { pat[k].i =  1365; pat[k].q = -1366; continue; }
        if (k == 7) { pat[k].i = -1366; pat[k].q =  1365; continue; }
        lfsr ^= lfsr << 13;
        lfsr ^= lfsr >> 17;
        lfsr ^= lfsr << 5;
        pat[k].i = (int16_t)((int32_t)(lfsr & 0x1FFFu) - 4096);
        pat[k].q = (int16_t)((int32_t)((lfsr >> 13) & 0x1FFFu) - 4096);
    }
}

static uint32_t expected_rx_word(caribou_smi_sample_complex_int16 s)
{
    uint32_t ui = (uint32_t)(s.i & 0x1FFF);
    uint32_t uq = (uint32_t)(s.q & 0x1FFF);
    return (2u << 30) | (ui << 17) | (1u << 16) | (1u << 14) | (uq << 1);
}

static size_t drain_rx_fifo(sys_st *sys, uint8_t *out, size_t max_bytes)
{
    caribou_fpga_set_smi_channel(&sys->fpga, caribou_fpga_smi_channel_0);
    caribou_fpga_set_smi_ctrl_data_direction(&sys->fpga, 1);
    io_utils_write_gpio(2, 0);
    io_utils_write_gpio(3, 1);
    usleep(50);

    size_t n = 0;
    for (size_t i = 0; i < max_bytes; i++)
    {
        if ((i % 4) == 0 && !io_utils_read_gpio(24)) break;
        io_utils_write_gpio(6, 0);
        usleep(1);
        io_utils_write_gpio(6, 1);
        if (out)
        {
            uint8_t b = 0;
            for (int bit = 0; bit < 8; bit++)
            {
                b |= (uint8_t)((io_utils_read_gpio(8 + bit) & 1) << bit);
            }
            out[n] = b;
        }
        n++;
    }
    io_utils_write_gpio(3, 0);
    caribou_fpga_set_smi_ctrl_data_direction(&sys->fpga, 0);
    return n;
}

static int run_rate_test(sys_st *sys, const char *label,
                         cariboulite_radio_sample_rate_en fs_en,
                         uint8_t gap, uint32_t rate_hz)
{
    const size_t PAT_LEN = 512;
    const size_t TX_TOTAL = 262144;
    caribou_smi_sample_complex_int16 pat[512];
    build_pattern(pat, PAT_LEN);

    caribou_smi_sample_complex_int16 *tx_buf = malloc(TX_TOTAL * sizeof(*tx_buf));
    if (!tx_buf) return -1;
    for (size_t i = 0; i < TX_TOTAL; i++) tx_buf[i] = pat[i % PAT_LEN];

    // 1. Safe baseline: TRXOFF, RFFE low_power, EEC=0 (PA cannot turn on -> ZERO RF!)
    caribou_smi_set_driver_streaming_state(&sys->smi, smi_stream_idle);
    caribou_fpga_set_io_ctrl_mode(&sys->fpga, 0, caribou_fpga_io_ctrl_rfm_low_power);
    at86rf215_radio_set_state(&sys->modem, at86rf215_rf_channel_900mhz, at86rf215_radio_state_cmd_trx_off);
    at86rf215_radio_set_state(&sys->modem, at86rf215_rf_channel_2400mhz, at86rf215_radio_state_cmd_trx_off);
    usleep(1000);

    cariboulite_radio_set_tx_samp_cutoff(&sys->radio_high, fs_en, cariboulite_radio_rx_f_cut_half_fs);
    caribou_fpga_set_debug_loopback_tx(&sys->fpga, false);
    caribou_fpga_set_sys_ctrl_tx_sample_gap(&sys->fpga, gap);

    at86rf215_iq_interface_config_st iq_cfg = {
        .loopback_enable = 0,
        .drv_strength = at86rf215_iq_drive_current_4ma,
        .common_mode_voltage = at86rf215_iq_common_mode_v_ieee1596_1v2,
        .tx_control_with_iq_if = 0, // EEC=0 -> zero RF emitted
        .radio09_mode = at86rf215_baseband_mode,
        .radio24_mode = at86rf215_iq_if_mode,
        .clock_skew = at86rf215_iq_clock_data_skew_4_906ns,
    };
    at86rf215_setup_iq_if(&sys->modem, &iq_cfg);
    at86rf215_radio_set_state(&sys->modem, at86rf215_rf_channel_2400mhz, at86rf215_radio_state_cmd_tx_prep);
    usleep(3000);

    drain_rx_fifo(sys, NULL, 8192);
    caribou_smi_invert_iq(&sys->smi, false);
    caribou_smi_set_sample_rate(&sys->smi, rate_hz);

    if (caribou_smi_set_driver_streaming_state(&sys->smi, smi_stream_tx_channel) != 0)
    {
        fprintf(stderr, "[FAIL] %s: failed to start TX stream\n", label);
        free(tx_buf);
        return -1;
    }

    int wrote = caribou_smi_write_timeout(&sys->smi, caribou_smi_channel_900, tx_buf, TX_TOTAL, 2000);
    uint32_t settle_us = (uint32_t)((24000ULL * 1000000ULL) / rate_hz) + 3000u;
    usleep(settle_us);

    // Phase A: verify AT86RF215 steady-state TX LVDS sync (SYNC=1, SF=0) before toggling EXTLB
    at86rf215_iq_interface_config_st iq_st = {0};
    at86rf215_get_iq_if_cfg(&sys->modem, &iq_st, 0); // clears sticky SYNC
    usleep(2000);
    at86rf215_get_iq_if_cfg(&sys->modem, &iq_st, 0);

    // Phase B: briefly snap EXTLB=1 to capture 1024 consecutive live samples into rx_fifo
    iq_cfg.loopback_enable = 1;
    at86rf215_setup_iq_if(&sys->modem, &iq_cfg);
    uint32_t cap_us = (uint32_t)((1500ULL * 1000000ULL) / rate_hz) + 500u;
    usleep(cap_us);
    iq_cfg.loopback_enable = 0;
    at86rf215_setup_iq_if(&sys->modem, &iq_cfg);

    int tx_underruns = caribou_smi_get_tx_underruns(&sys->smi);
    caribou_smi_set_driver_streaming_state(&sys->smi, smi_stream_idle);
    usleep(1000);

    uint8_t raw[1024 * 4 + 16];
    memset(raw, 0, sizeof(raw));
    size_t raw_bytes = drain_rx_fifo(sys, raw, 1024 * 4);

    int best_boff = -1, pat0 = -1, first_w = -1;
    size_t words_avail = (raw_bytes >= 8) ? (raw_bytes - 4) / 4 : 0;
    for (int boff = 0; boff < 4 && pat0 < 0; boff++)
    {
        for (size_t i = 0; i < words_avail && i < 16 && pat0 < 0; i++)
        {
            uint32_t w, w2;
            memcpy(&w, raw + boff + i * 4, 4);
            memcpy(&w2, raw + boff + (i + 1) * 4, 4);
            for (size_t p = 0; p < PAT_LEN; p++)
            {
                if (w == expected_rx_word(pat[p]) && w2 == expected_rx_word(pat[(p + 1) % PAT_LEN]))
                {
                    best_boff = boff;
                    pat0 = (int)p;
                    first_w = (int)i;
                    break;
                }
            }
        }
    }

    size_t total_checked = 0, consec = 0, mismatches = 0;
    if (pat0 >= 0)
    {
        total_checked = words_avail - (size_t)first_w;
        for (size_t j = 0; j < total_checked; j++)
        {
            uint32_t w;
            memcpy(&w, raw + best_boff + ((size_t)first_w + j) * 4, 4);
            if (w == expected_rx_word(pat[(pat0 + j) % PAT_LEN]))
            {
                if (mismatches == 0) consec++;
            }
            else
            {
                mismatches++;
            }
        }
    }

    bool ok = (wrote == (int)TX_TOTAL) &&
              (iq_st.synchronized_incoming_iq == 1) &&
              (iq_st.synchronization_failed == 0) &&
              (iq_st.in_failsafe_mode == 0) &&
              (tx_underruns == 0) &&
              (pat0 >= 0) &&
              (mismatches == 0) &&
              (consec >= 1000);

    printf("[%s] %-8s (gap=%u) | SYNC=%d SF=%d FAIL=%d U=%d | bit_exact=%zu/%zu mismatch=%zu\n",
           ok ? "PASS" : "FAIL", label, gap,
           iq_st.synchronized_incoming_iq, iq_st.synchronization_failed, iq_st.in_failsafe_mode,
           tx_underruns, consec, total_checked, mismatches);

    free(tx_buf);
    return ok ? 0 : -1;
}

int main(void)
{
    CARIBOULITE_CONFIG_DEFAULT(sys);
    sys.skip_signal_handlers = true;
    int ret = cariboulite_init_driver(&sys, NULL);
    if (ret != 0)
    {
        fprintf(stderr, "cariboulite_init_driver failed (%d)\n", ret);
        return 1;
    }

    printf("CaribouLite Zero-RF TX Digital Loopback (FPGA v%u, SMI v%u)\n",
           sys.fpga.versions.sys_ver, sys.fpga.versions.smi_ctrl_mod_ver);

    int fails = 0;
    if (run_rate_test(&sys, "4.0 MSPS", cariboulite_radio_rx_sample_rate_4000khz, 0, 4000000) != 0) fails++;
    if (run_rate_test(&sys, "2.0 MSPS", cariboulite_radio_rx_sample_rate_2000khz, 1, 2000000) != 0) fails++;
    if (run_rate_test(&sys, "1.0 MSPS", cariboulite_radio_rx_sample_rate_1000khz, 3, 1000000) != 0) fails++;
    if (run_rate_test(&sys, "0.4 MSPS", cariboulite_radio_rx_sample_rate_400khz,  9,  400000) != 0) fails++;

    // Guaranteed safe teardown
    at86rf215_iq_interface_config_st iq_off = {
        .loopback_enable = 0,
        .drv_strength = at86rf215_iq_drive_current_2ma,
        .common_mode_voltage = at86rf215_iq_common_mode_v_ieee1596_1v2,
        .tx_control_with_iq_if = 0,
        .radio09_mode = at86rf215_baseband_mode,
        .radio24_mode = at86rf215_baseband_mode,
        .clock_skew = at86rf215_iq_clock_data_skew_4_906ns,
    };
    at86rf215_setup_iq_if(&sys.modem, &iq_off);
    at86rf215_radio_set_state(&sys.modem, at86rf215_rf_channel_900mhz, at86rf215_radio_state_cmd_trx_off);
    at86rf215_radio_set_state(&sys.modem, at86rf215_rf_channel_2400mhz, at86rf215_radio_state_cmd_trx_off);
    caribou_fpga_set_io_ctrl_mode(&sys.fpga, 0, caribou_fpga_io_ctrl_rfm_low_power);
    cariboulite_release_driver(&sys);

    printf("RESULT: %s (%d/4 rates passed)\n", fails == 0 ? "PASS" : "FAIL", 4 - fails);
    return fails == 0 ? 0 : 2;
}
