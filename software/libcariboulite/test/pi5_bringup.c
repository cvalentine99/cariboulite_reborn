/*
 * First power-up check for a CaribouLite on a Raspberry Pi 5 / CM5.
 *
 * Goes through the board one part at a time and stops at the first that
 * doesn't answer, so a fault shows up where it is. RECEIVE ONLY: it never
 * puts the radio in a transmit state.
 *
 *   pi5_bringup [seconds per channel]      (default 4)
 *
 * The library's own log goes to stderr. Build it with pi5_bringup.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "cariboulite_setup.h"
#include "cariboulite_config_default.h"
#include "cariboulite_radio.h"
#include "hat/hat.h"

CARIBOULITE_CONFIG_STATIC_DEFAULT(sys);

#define SAMPLE_RATE     4000000.0
#define SAVE_SAMPLES    (1024 * 1024)

static int problems = 0;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? " ok " : "FAIL", what);
    fflush(stdout);
    if (!ok) problems++;
    return ok;
}

static int stop(const char *hint)
{
    printf("\nSTOPPED: %s\n", hint);
    return 1;
}

//==========================================================================
static void check_stream(cariboulite_radio_state_st *radio, const char *name, double freq, double seconds)
{
    static uint8_t buf[CARIBOU_SMI_RP1_BATCH_LEN];
    char line[200];

    printf("\n%s, receiving at %.3f MHz for %.0f s\n", name, freq / 1e6, seconds);

    double f = freq;
    if (!check(cariboulite_radio_set_frequency(radio, true, &f) == 0, "tuned")) return;
    if (!check(cariboulite_radio_activate_channel(radio, cariboulite_channel_dir_rx, true) == 0, "receiver on")) return;

    uint32_t *save = malloc(SAVE_SAMPLES * 4);
    size_t saved = 0;
    uint64_t words = 0, bad = 0, same = 0;
    double sum_i = 0, sum_q = 0, sum_sq = 0;
    int peak = 0;
    uint32_t prev = 0;

    // Let it settle. From here on the count and the clock belong together.
    int r = 0;
    double t0 = now();
    while (now() - t0 < 0.3) r = caribou_smi_rp1_read(sys.smi.rp1, buf, sizeof(buf), 500);
    caribou_smi_rp1_get_dropped(sys.smi.rp1);
    t0 = now();
    double t = t0;
    while (r > 0 && t - t0 < seconds)
    {
        r = caribou_smi_rp1_read(sys.smi.rp1, buf, sizeof(buf), 500);
        t = now();
        if (r <= 0) break;
        for (int k = 0; k < r / 4; k++)
        {
            uint32_t s;
            memcpy(&s, buf + k * 4, 4);
            if (save && saved < SAVE_SAMPLES) save[saved++] = s;
            words++;
            if ((s & 0xC001C000) != 0x80004000) { bad++; continue; }
            if ((s & ~1u) == (prev & ~1u)) same++;
            prev = s;
            int i = (int)((s >> 17) & 0x1FFF), q = (int)((s >> 1) & 0x1FFF);
            if (i >= 0x1000) i -= 0x2000;
            if (q >= 0x1000) q -= 0x2000;
            sum_i += i; sum_q += q; sum_sq += (double)i * i + (double)q * q;
            if (abs(i) > peak) peak = abs(i);
            if (abs(q) > peak) peak = abs(q);
        }
    }
    uint32_t dropped = caribou_smi_rp1_get_dropped(sys.smi.rp1);
    cariboulite_radio_activate_channel(radio, cariboulite_channel_dir_rx, false);

    if (!check(words > 0, "samples arrive")) { free(save); return; }

    // Doubled or missing samples show up here, whatever they contain
    double rate = words / (t - t0);
    snprintf(line, sizeof(line), "rate: %.4f million samples/s (expected %.1f)", rate / 1e6, SAMPLE_RATE / 1e6);
    check(rate > SAMPLE_RATE * 0.995 && rate < SAMPLE_RATE * 1.005, line);
    snprintf(line, sizeof(line), "format: %llu of %llu samples damaged", (unsigned long long)bad, (unsigned long long)words);
    check(bad == 0, line);
    snprintf(line, sizeof(line), "lost by this computer: %u times", dropped);
    check(dropped == 0, line);

    uint64_t n = words - bad;
    if (n)
    {
        double mi = sum_i / n, mq = sum_q / n;
        double rms = sum_sq / n - mi * mi - mq * mq;
        // print the variance's root without needing libm
        double x = rms > 1 ? rms : 1;
        for (int k = 0; k < 40; k++) x = 0.5 * (x + rms / x);
        printf("         signal: average I %.1f Q %.1f, noise level %.1f, peak %d of 4095, %.2f%% repeats\n",
               mi, mq, rms > 0 ? x : 0.0, peak, 100.0 * same / n);
        check(rms > 0.01, "the signal moves (not stuck at one value)");
    }

    if (save)
    {
        snprintf(line, sizeof(line), "rx_%.0fMHz.raw", freq / 1e6);
        FILE *out = fopen(line, "wb");
        if (out)
        {
            fwrite(save, 4, saved, out);
            fclose(out);
            printf("         first %zu samples saved to %s\n", saved, line);
        }
        free(save);
    }
}

//==========================================================================
static int run(double seconds)
{
    char line[200];
    struct utsname u;
    uname(&u);
    printf("1. This computer (kernel %s)\n", u.release);
    int spi = access("/dev/spidev1.0", R_OK | W_OK) == 0 && access("/dev/spidev1.1", R_OK | W_OK) == 0;
    check(spi, "SPI ports /dev/spidev1.0 and 1.1");
    check(access("/dev/pio0", R_OK | W_OK) == 0, "PIO /dev/pio0");
    check(access("/dev/gpiomem0", R_OK | W_OK) == 0, "pins /dev/gpiomem0");
    if (problems) return stop("the Pi isn't set up yet, the HAT was not touched");

    int known = hat_detect_board(&sys.board_info) == 1;
    if (known) printf("  board says: %s %s, version %s\n", sys.board_info.product_vendor,
                      sys.board_info.product_name, sys.board_info.product_version);
    else printf("  the Pi did not identify a HAT, going on without\n");

    if (!check(cariboulite_setup_io(&sys) == 0 && io_utils_is_rp1(), "pins taken over"))
        return stop("pin setup failed");

    printf("\n2. FPGA\n");
    if (!check(caribou_fpga_init(&sys.fpga, &sys.spi_dev) == 0, "link opened")) return stop("SPI setup failed");
    double t = now();
    sys.force_fpga_reprogramming = 1;
    int ok = cariboulite_configure_fpga(&sys, cariboulite_firmware_source_blob, NULL) == 0;
    snprintf(line, sizeof(line), "loaded, in %.1f s", now() - t);
    if (!check(ok, line)) return stop("the FPGA didn't load. Is the HAT on and seated?");

    caribou_fpga_versions_st first, v;
    caribou_fpga_get_versions(&sys.fpga, &first);
    int wrong = 0;
    for (int i = 0; i < 1000; i++)
    {
        memset(&v, 0, sizeof(v));
        caribou_fpga_get_versions(&sys.fpga, &v);
        if (memcmp(&v, &first, sizeof(v)) != 0) wrong++;
    }
    snprintf(line, sizeof(line), "answers: version %d, %d of 1000 reads wrong", first.sys_ver, wrong);
    if (!check(wrong == 0, line)) return stop("the SPI link to the FPGA is unreliable");

    printf("\n3. Radio chip (AT86RF215)\n");
    if (!check(at86rf215_init(&sys.modem, &sys.spi_dev) == 0, "link opened")) return stop("radio chip setup failed");
    uint8_t pn = 0, vn = 0, p = 0;
    at86rf215_get_versions(&sys.modem, &pn, &vn);
    wrong = 0;
    for (int i = 0; i < 1000; i++)
    {
        at86rf215_get_versions(&sys.modem, &p, NULL);
        if (p != pn) wrong++;
    }
    at86rf215_close(&sys.modem);
    snprintf(line, sizeof(line), "answers: part 0x%02X version %d, %d of 1000 reads wrong", pn, vn, wrong);
    if (!check((pn == 0x34 || pn == 0x35) && wrong == 0, line)) return stop("the radio chip doesn't answer correctly");

    printf("\n4. Mixer (RFFC507x, only on the full version)\n");
    rffc507x_device_id_st id;
    memset(&id, 0, sizeof(id));
    if (rffc507x_init(&sys.mixer, &sys.spi_dev) == 0)
    {
        rffc507x_readback_status(&sys.mixer, &id, NULL);
        rffc507x_release(&sys.mixer);
    }
    int mixer = id.device_id == 0x1140 || id.device_id == 0x11C0;
    if (!known) sys.board_info.numeric_product_id = mixer ? system_type_cariboulite_full : system_type_cariboulite_ism;
    sys.sys_type = (system_type_en)sys.board_info.numeric_product_id;
    snprintf(line, sizeof(line), "answers: id 0x%04X", id.device_id);
    if (sys.sys_type == system_type_cariboulite_full)
    {
        if (!check(mixer, line)) return stop("this board should have a mixer, and it doesn't answer");
    }
    else printf("  none, this is the ISM version\n");

    printf("\n5. Everything together\n");
    if (!check(cariboulite_init_submodules(&sys) == 0, "radio started, receive only")) return stop("radio startup failed");
    sys.system_status = sys_status_full_init;

    check_stream(&sys.radio_low, "6. Low band", 915e6, seconds);
    check_stream(&sys.radio_high, "7. 2.4 GHz band", 2420e6, seconds);
    return 0;
}

int main(int argc, char **argv)
{
    double seconds = argc > 1 ? atof(argv[1]) : 4;
    if (seconds < 1) seconds = 1;

    int ret = run(seconds);
    if (sys.system_status == sys_status_full_init) cariboulite_release_submodules(&sys);
    if (io_utils_is_rp1())
    {
        // leave the radio chip and the mixer in reset
        io_utils_write_gpio(sys.modem.reset_pin, 0);
        io_utils_write_gpio(sys.mixer.reset_pin, 0);
    }
    if (ret == 0) printf(problems ? "\n%d PROBLEM(S)\n" : "\nALL PASSED\n", problems);
    return ret || problems;
}
