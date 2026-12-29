/*
 * Runs caribou_smi_rp1.c, including its PIO program, against a cycle by cycle
 * model of the FPGA's sample bus (firmware/smi_ctrl.v). Runs anywhere:
 *
 *   gcc -O2 -Wall -DCARIBOU_SMI_HAVE_PIOLIB -I. -I../.. -o test_rp1 \
 *       test_caribou_smi_rp1.c ../caribou_smi_rp1.c ../../zf_log/zf_log.c -lpthread
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "piolib.h"
#include "io_utils/io_utils.h"
#include "../caribou_smi_rp1.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

//=============================== the simulated board ============================
struct sim { int unused; } the_pio;

#define HIST 16
static struct
{
    // settings
    int out_delay;          // 5 ns cycles from falling clock edge to valid data
    int sample_period;      // cycles between samples from the radio
    volatile int radio_on;
    volatile int overflow_once;
    volatile int fail;
    volatile int lose_edges;  // read clock edges the FPGA doesn't see
    volatile int lose_at, lose_at_edges, lose_after;    // the same, from this word on, some chunks later
    volatile int lose_on_enable, lose_on_enable_edges;  // the same, the next few times it is enabled

    // pins
    int level[28], is_out[28];
    int data_driven_by_pi;

    // state machine
    uint16_t prog[32];
    pio_sm_config cfg;
    volatile int enabled;
    int pc, delay, soe;
    uint32_t isr; int isr_count;

    // FPGA
    uint32_t fifo[1024]; unsigned wr, rd;
    uint32_t next_sample, lost;
    int byte_cnt;           // int_cnt_rx / 8
    uint32_t pulled, word;
    int pull_in;            // cycles until the FIFO pull takes effect
    uint8_t data_now, data_next; int data_in;
    long t;
    // the last few pin states, for the PIO's two-cycle input synchronizer
    uint8_t h_data[HIST]; int h_req[HIST];
} s;

static uint32_t encode(uint32_t n)      // a 26-bit counter with the sync bits around it
{
    return 0x80004000u | ((n >> 13) & 0x1FFF) << 17 | (n & 0x1FFF) << 1;
}
static uint32_t decode(uint32_t w) { return ((w >> 17) & 0x1FFF) << 13 | ((w >> 1) & 0x1FFF); }

static void fpga_clock_fell(void)
{
    uint32_t w = s.word;
    s.data_next = w >> (8 * s.byte_cnt);
    s.data_in = s.out_delay;
    s.data_now = 0xA5;                      // garbage while it changes
    if (s.byte_cnt == 1) s.pull_in = 10;    // two 62.5 MHz clocks, plus one to be safe
    if (s.byte_cnt == 3) s.word = s.pulled;
    s.byte_cnt = (s.byte_cnt + 1) & 3;
}

static void tick_fpga(void)
{
    s.t++;
    // radio
    if (s.radio_on && s.t % s.sample_period == 0)
    {
        if (s.wr - s.rd < 1023) s.fifo[s.wr++ % 1024] = encode(s.next_sample);
        else s.lost++;
        s.next_sample++;
    }
    // FPGA
    if (s.data_in && --s.data_in == 0) s.data_now = s.data_next;
    if (s.pull_in && --s.pull_in == 0 && s.wr != s.rd) s.pulled = s.fifo[s.rd++ % 1024];
    s.h_data[s.t % HIST] = s.data_now;
    s.h_req[s.t % HIST] = s.wr != s.rd;

}

static void tick(uint32_t *out, int *got)
{
    tick_fpga();
    if (s.delay) { s.delay--; return; }
    uint16_t op = s.prog[s.pc];
    int soe = (op >> 12) & 1;
    if (s.soe && !soe)
    {
        if (s.lose_edges) s.lose_edges--;
        else fpga_clock_fell();
    }
    s.soe = soe;
    if ((op & 0xE0FF) == (0x2080 | 24))         // wait 1 gpio 24
    {
        if (!s.h_req[(s.t - 2) % HIST]) return;
    }
    else if ((op & 0xE0FF) == 0x4008)           // in pins, 8 (shift right)
    {
        s.isr = s.isr >> 8 | (uint32_t)s.h_data[(s.t - 2) % HIST] << 24;
        if (++s.isr_count == 4) { *out = s.isr; *got = 1; s.isr_count = 0; }
    }
    else if ((op & 0xE0FF) != 0xA042)           // nop
    {
        printf("unexpected instruction %04x\n", op); exit(1);
    }
    s.delay = (op >> 8) & 0xF;
    s.pc = s.pc == (int)s.cfg.wrap ? (int)s.cfg.wrap_target : s.pc + 1;
}

PIO pio_open(uint i) { (void)i; return &the_pio; }
void pio_close(PIO p) { (void)p; CHECK(s.is_out[6] == 1 && s.level[6] == 1); }
void pio_enable_fatal_errors(PIO p, bool on) { (void)p; (void)on; }
bool pio_get_error(PIO p) { (void)p; return false; }
int pio_claim_unused_sm(PIO p, bool r) { (void)p; (void)r; return 0; }
uint pio_add_program(PIO p, const pio_program_t *g) { (void)p; memcpy(s.prog + 7, g->instructions, g->length * 2); return 7; }
pio_sm_config pio_get_default_sm_config(void) { return (pio_sm_config){0}; }
void sm_config_set_in_pins(pio_sm_config *c, uint pin) { c->in_base = pin; }
void sm_config_set_sideset(pio_sm_config *c, uint b, bool o, bool d) { (void)c; CHECK(b == 1 && !o && !d); }
void sm_config_set_sideset_pins(pio_sm_config *c, uint pin) { c->sideset_base = pin; }
void sm_config_set_in_shift(pio_sm_config *c, bool r, bool a, uint t) { (void)c; CHECK(r && a && t == 32); }
void sm_config_set_fifo_join(pio_sm_config *c, int j) { (void)c; (void)j; }
void sm_config_set_wrap(pio_sm_config *c, uint t, uint w) { c->wrap_target = t; c->wrap = w; }
void sm_config_set_clkdiv(pio_sm_config *c, float d) { (void)c; CHECK(d == 1.0f); }
void pio_sm_init(PIO p, uint sm, uint pc, const pio_sm_config *c)
{
    (void)p; (void)sm; s.cfg = *c; s.pc = pc; s.delay = 0; s.isr_count = 0; s.soe = 1;
    CHECK(c->in_base == 8 && c->sideset_base == 6);
}
void pio_sm_set_pins_with_mask(PIO p, uint sm, uint32_t v, uint32_t m) { (void)p; (void)sm; CHECK(v == 1 << 6 && m == 1 << 6); }
void pio_sm_set_consecutive_pindirs(PIO p, uint sm, uint b, uint n, bool o) { (void)p; (void)sm; (void)o; CHECK(b == 6 && n == 1); }
void pio_gpio_init(PIO p, uint pin) { (void)p; CHECK(pin == 6); }
int pio_sm_config_xfer_flags(PIO p, uint sm, uint d, uint z, uint n, uint f)
{ (void)p; (void)sm; (void)d; (void)z; (void)n; CHECK(f == (PIO_DMA_CYCLIC | PIO_DMA_FORCE_HEAVY)); return 0; }
void pio_sm_set_enabled(PIO p, uint sm, bool on)
{
    (void)p; (void)sm;
    if (on && s.lose_on_enable) { s.lose_on_enable--; s.lose_edges = s.lose_on_enable_edges; }
    s.enabled = on;
}

int pio_sm_xfer_data(PIO p, uint sm, uint dir, uint bytes, void *data)
{
    (void)p; (void)sm; (void)dir;
    uint32_t *out = data;
    if (s.lose_after) s.lose_after--;
    // blocks for good while nothing comes, like the real one
    int skip = s.overflow_once ? 2 : 0;     // chunks overwritten before we got here
    for (uint i = 0; i < bytes / 4 * (1 + skip); )
    {
        int got = 0; uint32_t w = 0;
        if (s.lose_at_edges && !s.lose_after && i == (uint)s.lose_at) { s.lose_edges = s.lose_at_edges; s.lose_at_edges = 0; }
        while (!s.enabled || !s.radio_on) { if (s.fail) return -EIO; usleep(500); }
        if (s.fail) return -EIO;
        // cancelling the thread must not cut the simulated hardware short
        int old;
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
        for (int k = 0; k < 41 && s.enabled && !got; k++) tick(&w, &got);
        pthread_setcancelstate(old, &old);
        if (got) { if (i >= bytes / 4 * skip) out[i - bytes / 4 * skip] = w; i++; }
    }
    if (skip) { s.overflow_once = 0; return -EOVERFLOW; }
    return 0;
}

// io_utils
void io_utils_write_gpio(int g, int v)
{
    if (g == 6 && s.level[g] && !v && s.is_out[g]) fpga_clock_fell();
    s.level[g] = v;
    for (int i = 0; i < 100; i++) tick_fpga();
}
int io_utils_read_gpio(int g) { return s.data_now >> (g - 8) & 1; }
void io_utils_setup_gpio(int g, io_utils_dir_en d, io_utils_pull_en p)
{
    (void)p; s.is_out[g] = d == io_utils_dir_output;
    if (g >= 8 && g <= 15 && s.is_out[g]) s.data_driven_by_pi = 1;
}

//=================================== the tests ===================================
static uint32_t buf[32768];
static int garbage;     // words without the sync bits in the last breaks()

// reads n samples and counts places where the counter doesn't go up by one
static int breaks(caribou_smi_rp1_st *dev, size_t n, uint32_t *first)
{
    int bad = 0; uint32_t prev = 0;
    garbage = 0;
    size_t done = 0;
    while (done < n)
    {
        int r = caribou_smi_rp1_read(dev, (uint8_t*)buf, sizeof(buf), 3000);
        if (r <= 0) return -1;
        for (int i = 0; i < r / 4; i++, done++)
        {
            if ((buf[i] & 0xC001C000) != 0x80004000) { bad++; garbage++; }
            uint32_t v = decode(buf[i]);
            if (done && v != ((prev + 1) & 0x3FFFFFF)) bad++;
            if (!done && first) *first = v;
            prev = v;
        }
    }
    return bad;
}

static void reset(int misalign)
{
    memset(&s, 0, sizeof(s));
    s.level[6] = 1;
    s.out_delay = 5; s.sample_period = 50; s.radio_on = 1; s.byte_cnt = misalign;
}

int main(void)
{
    // clean stream at 4 MSPS, whatever byte the FPGA starts on
    for (int m = 0; m < 4; m++)
    {
        reset(m);
        // what the FPGA would still hold from an earlier stream
        for (int i = 0; i < 1000; i++) s.fifo[s.wr++ % 1024] = encode(0x2000000 + i);
        caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
        CHECK(caribou_smi_rp1_start(dev, 1) == 0);
        CHECK(s.level[3] == 1 && s.level[2] == 1 && s.level[7] == 1);
        uint32_t first = 0;
        int b = breaks(dev, 200000, &first);
        printf("start on byte %d: %d breaks\n", m, b);
        CHECK(b == 0 && first < 0x2000000);

        // stop in the middle of whatever it was doing, start again
        for (int k = 0; k < 25; k++)
        {
            CHECK(caribou_smi_rp1_stop(dev) == 0);
            CHECK(caribou_smi_rp1_start(dev, 0) == 0 && s.level[2] == 0);
            CHECK(breaks(dev, 20000, NULL) == 0);
        }

        // losing chunks in the kernel is one break and no lost alignment
        s.overflow_once = 1;
        while (s.overflow_once) usleep(100);
        caribou_smi_rp1_flush(dev);
        CHECK(breaks(dev, 100000, NULL) <= 1);
        CHECK(caribou_smi_rp1_get_dropped(dev) >= 1);
        caribou_smi_rp1_close(dev);
        CHECK(!s.data_driven_by_pi);
    }

    // how slow may the FPGA's outputs be?
    int slowest = 0;
    for (int d = 1; d <= 12; d++)
    {
        reset(0); s.out_delay = d;
        caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
        caribou_smi_rp1_start(dev, 0);
        if (breaks(dev, 20000, NULL) == 0 && slowest == d - 1) slowest = d;
        caribou_smi_rp1_close(dev);
    }
    printf("works with FPGA output delays up to %d ns\n", slowest * 5);
    CHECK(slowest >= 6);

    // the FPGA misses read clock edges: reported, and one gap in the samples
    for (int d = 5; d <= slowest; d++)
    {
        for (int n = 1; n <= 4; n++)
        {
            reset(0); s.out_delay = d;
            caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
            caribou_smi_rp1_start(dev, 0);
            CHECK(breaks(dev, 20000, NULL) == 0);
            s.lose_edges = n;
            while (s.lose_edges) usleep(100);
            usleep(20000);
            caribou_smi_rp1_flush(dev);
            int b = breaks(dev, 200000, NULL);
            // 4 is a whole sample, which can't be noticed
            uint32_t dropped = caribou_smi_rp1_get_dropped(dev);
            if (b > 1 || (n < 4 && dropped == 0)) printf("delay %d ns, %d edges lost: %d breaks, %u reported\n", d * 5, n, b, dropped);
            CHECK(b >= 0 && b <= 1 && (n == 4 || dropped > 0));
            caribou_smi_rp1_close(dev);
        }
    }

    // it misses more of them just as it has been put back in step
    for (int n = 1; n < 4; n++)
    {
        for (int again = 1; again <= 2; again++)
        {
            reset(0);
            caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
            caribou_smi_rp1_start(dev, 0);
            CHECK(breaks(dev, 20000, NULL) == 0);
            s.lose_on_enable_edges = n;
            s.lose_on_enable = again;
            s.lose_edges = 1;
            breaks(dev, 600000, NULL);      // time to recover
            int b = breaks(dev, 200000, NULL);
            if (b) printf("%d edges lost %d times while getting back in step: %d breaks\n", n, again, b);
            CHECK(b == 0 && s.lose_on_enable == 0);
            caribou_smi_rp1_close(dev);
        }
    }

    // it happens elsewhere in a chunk: no garbage is passed on. In the last 8
    // words it goes unnoticed until the next chunk, so those aren't tried.
    for (int n = 1; n < 4; n++)
    {
        static const int at[] = { 0, 1, 1000, 1800, 1860, 1920, 2000, 2030 };
        for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++)
        {
            reset(0);
            caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
            caribou_smi_rp1_start(dev, 0);
            CHECK(breaks(dev, 20000, NULL) == 0);
            s.lose_at = at[i];
            s.lose_after = 4;
            s.lose_at_edges = n;
            int b = breaks(dev, 300000, NULL);
            if (b != 1 || garbage) printf("%d edges lost at word %d: %d breaks, %d words of garbage\n", n, at[i], b, garbage);
            CHECK(b == 1 && garbage == 0 && caribou_smi_rp1_get_dropped(dev) == 1);
            caribou_smi_rp1_close(dev);
        }
    }

    // radio silent: read times out, and stopping doesn't hang
    reset(0); s.radio_on = 0;
    caribou_smi_rp1_st *dev = caribou_smi_rp1_open();
    CHECK(caribou_smi_rp1_read(dev, (uint8_t*)buf, 4096, 10) == 0);     // not started
    CHECK(caribou_smi_rp1_start(dev, 0) == 0);
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK(caribou_smi_rp1_read(dev, (uint8_t*)buf, 4096, 50) == 0);
    CHECK(caribou_smi_rp1_stop(dev) == 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("silent radio: timeout and stop took %.0f ms\n", ms);
    CHECK(ms >= 49 && ms < 1000);

    // a driver error reaches the reader
    CHECK(caribou_smi_rp1_start(dev, 0) == 0);
    s.fail = 1;
    CHECK(caribou_smi_rp1_read(dev, (uint8_t*)buf, 4096, 2000) == -1);
    s.fail = 0;

    // an application that stops reading loses data, and is told
    s.radio_on = 1;
    CHECK(caribou_smi_rp1_start(dev, 0) == 0);
    int dropped = 0;
    for (int i = 0; i < 2000 && !dropped; i++) { usleep(5000); dropped = caribou_smi_rp1_get_dropped(dev); }
    CHECK(dropped > 0);
    // what was queued is still intact
    CHECK(breaks(dev, 500000, NULL) == 0);
    caribou_smi_rp1_close(dev);

    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
