#ifndef ZF_LOG_LEVEL
    #define ZF_LOG_LEVEL ZF_LOG_VERBOSE
#endif
#define ZF_LOG_DEF_SRCLOC ZF_LOG_SRCLOC_LONG
#define ZF_LOG_TAG "CARIBOU_SMI_RP1"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "zf_log/zf_log.h"
#include "io_utils/io_utils.h"
#include "caribou_smi_rp1.h"

#define PIN_CHANNEL     2       // "SA3": 0 = 900 MHz, 1 = 2.4 GHz
#define PIN_DIR         3       // "SA2": 1 = FPGA drives the data pins
#define PIN_SOE         6       // read clock, the FPGA acts on its falling edge
#define PIN_SWE         7       // write clock, unused here and kept high
#define PIN_DATA        8       // 8 pins
#define PIN_READ_REQ    24      // high while the FPGA has samples waiting

#define SAMPLE_BYTES    4
#define IS_SAMPLE(s)    (((s) & 0xC001C000) == 0x80004000)

//=========================================================================
void caribou_smi_rp1_setup_ios(void)
{
    // levels first, so that no clock edge appears when the outputs turn on
    io_utils_write_gpio(PIN_SOE, 1);
    io_utils_write_gpio(PIN_SWE, 1);
    io_utils_write_gpio(PIN_DIR, 0);
    io_utils_write_gpio(PIN_CHANNEL, 0);
    io_utils_setup_gpio(PIN_SOE, io_utils_dir_output, io_utils_pull_up);
    io_utils_setup_gpio(PIN_SWE, io_utils_dir_output, io_utils_pull_up);
    io_utils_setup_gpio(PIN_DIR, io_utils_dir_output, io_utils_pull_off);
    io_utils_setup_gpio(PIN_CHANNEL, io_utils_dir_output, io_utils_pull_off);

    for (int i = 0; i < 8; i++)
    {
        io_utils_setup_gpio(PIN_DATA + i, io_utils_dir_input, io_utils_pull_off);
    }
    // reads as "nothing waiting" when no FPGA drives it
    io_utils_setup_gpio(PIN_READ_REQ, io_utils_dir_input, io_utils_pull_down);
}

//=========================================================================
int caribou_smi_rp1_find_alignment(const uint8_t* buffer, size_t len)
{
    if (len < 8 * SAMPLE_BYTES) return -1;

    size_t words = len / SAMPLE_BYTES - 1;
    size_t best = 0;
    int best_offs = -1;

    for (int offs = 0; offs < SAMPLE_BYTES; offs++)
    {
        size_t match = 0;
        for (size_t i = 0; i < words; i++)
        {
            uint32_t s;
            memcpy(&s, buffer + offs + i * SAMPLE_BYTES, sizeof(s));
            if (IS_SAMPLE(s)) match++;
        }
        if (match > best)
        {
            best = match;
            best_offs = offs;
        }
    }
    // the odd bad word is fine, a chance match is not
    return (best * 10 >= words * 9) ? best_offs : -1;
}

#ifdef CARIBOU_SMI_HAVE_PIOLIB

#include "piolib.h"

/*
 * One sample per loop, in 5 ns cycles:
 *
 *      wait 1 gpio 24     side 1           a sample is waiting
 *      nop                side 0 [4]   \
 *      nop                side 1 [3]    |  four times
 *      in pins, 8         side 1       /
 *
 * The FPGA puts out the next byte after each falling edge and holds it until
 * the one after. "in" sees the pins as they were two cycles earlier, so it is
 * placed at the very end of the byte: about 35 ns after the edge.
 *
 * 41 cycles per sample is 19.5 MB/s, against 16 MB/s at 4 MSPS. The spare
 * lets the FPGA's FIFO drain again after a hold-up.
 */
#define OP_WAIT_REQ     (0x3080 | PIN_READ_REQ)
#define OP_CLK_LOW      0xa442
#define OP_CLK_HIGH     0xb342
#define OP_IN_BYTE      0x5008
static const uint16_t rx_instructions[] =
{
    OP_WAIT_REQ,
    OP_CLK_LOW, OP_CLK_HIGH, OP_IN_BYTE,
    OP_CLK_LOW, OP_CLK_HIGH, OP_IN_BYTE,
    OP_CLK_LOW, OP_CLK_HIGH, OP_IN_BYTE,
    OP_CLK_LOW, OP_CLK_HIGH, OP_IN_BYTE,
};
#define RX_LENGTH       (sizeof(rx_instructions) / sizeof(rx_instructions[0]))

// The kernel's DMA ring: 32 ms at 4 MSPS
#define DMA_CHUNK       8192
#define DMA_CHUNKS      64

// Our own buffer behind it: 262 ms at 4 MSPS. A power of two.
#define RING_SIZE       (4u * 1024 * 1024)

// Chunks to look for whole samples in before passing data on regardless
#define ALIGN_TRIES     8

// Times to bring the FPGA back in step before doing without
#define MAX_REALIGNS    4

// Words at the end of a chunk that are looked at separately, see lost_step
#define TAIL_WORDS      16

struct caribou_smi_rp1
{
    bool running;
    PIO pio;
    int sm;
    uint prog_offs;
    pio_sm_config config;
    pthread_t thread;

    pthread_mutex_t bus_mtx;        // guards stopping and the clock pin
    bool stopping;

    pthread_mutex_t mtx;            // guards everything below
    pthread_cond_t data_ready;
    bool stopped;
    uint8_t* ring;
    uint64_t written;               // total bytes in and out of the ring
    uint64_t consumed;
    uint32_t dropped;
    int error;
};

//=========================================================================
/*
 * Steps the FPGA to the first byte of a sample, by hand.
 *
 * It counts bytes from its own reset, so an earlier stream can have left it
 * anywhere. Starting there would do more than shift the data: the FPGA takes
 * the next sample from its FIFO at the second byte, and when that is the last
 * one the state machine clocks, the read request is still out of date as it
 * looks at it again. Every time the FIFO runs empty a sample is then doubled.
 */
static void align_fpga(void)
{
    uint8_t data[32 * SAMPLE_BYTES] = {0};

    for (size_t i = 0; i < sizeof(data); i++)
    {
        io_utils_write_gpio(PIN_SOE, 0);
        io_utils_write_gpio(PIN_SOE, 1);
        for (int bit = 0; bit < 8; bit++)
        {
            data[i] |= (io_utils_read_gpio(PIN_DATA + bit) & 1) << bit;
        }
    }

    int offs = caribou_smi_rp1_find_alignment(data, sizeof(data));
    if (offs < 0)
    {
        ZF_LOGW("no samples from the FPGA yet, can't align to them");
        return;
    }
    while (offs--)
    {
        io_utils_write_gpio(PIN_SOE, 0);
        io_utils_write_gpio(PIN_SOE, 1);
    }
}

//=========================================================================
/*
 * Sets the state machine to its first instruction and gives it the clock pin.
 * The pin is high at that time, so that this causes no edge.
 */
static void prepare_sm(caribou_smi_rp1_st* dev)
{
    pio_sm_init(dev->pio, dev->sm, dev->prog_offs, &dev->config);
    pio_sm_set_pins_with_mask(dev->pio, dev->sm, 1u << PIN_SOE, 1u << PIN_SOE);
    pio_sm_set_consecutive_pindirs(dev->pio, dev->sm, PIN_SOE, 1, true);
    pio_gpio_init(dev->pio, PIN_SOE);
}

//=========================================================================
/*
 * Brings the FPGA and the state machine back in step while receiving. Finding
 * the samples again in the data is not enough, see align_fpga.
 */
static void realign(caribou_smi_rp1_st* dev)
{
    pthread_mutex_lock(&dev->bus_mtx);
    if (!dev->stopping)
    {
        pio_sm_set_enabled(dev->pio, dev->sm, false);
        io_utils_write_gpio(PIN_SOE, 1);
        io_utils_setup_gpio(PIN_SOE, io_utils_dir_output, io_utils_pull_up);
        align_fpga();
        prepare_sm(dev);
        pio_sm_set_enabled(dev->pio, dev->sm, true);
    }
    pthread_mutex_unlock(&dev->bus_mtx);
}

//=========================================================================
static void ring_push(caribou_smi_rp1_st* dev, const uint8_t* data, size_t len)
{
    pthread_mutex_lock(&dev->mtx);
    if (RING_SIZE - (dev->written - dev->consumed) < len)
    {
        // the application is late: lose this chunk, keep what is queued
        dev->dropped++;
    }
    else
    {
        size_t pos = dev->written % RING_SIZE;
        size_t first = RING_SIZE - pos < len ? RING_SIZE - pos : len;
        memcpy(dev->ring + pos, data, first);
        memcpy(dev->ring, data + first, len - first);
        dev->written += len;
        pthread_cond_signal(&dev->data_ready);
    }
    pthread_mutex_unlock(&dev->mtx);
}

//=========================================================================
static size_t count_bad(const uint8_t* data, size_t len)
{
    size_t bad = 0;
    for (size_t i = 0; i < len; i += SAMPLE_BYTES)
    {
        uint32_t s;
        memcpy(&s, data + i, sizeof(s));
        if (!IS_SAMPLE(s)) bad++;
    }
    return bad;
}

//=========================================================================
/*
 * Whether a byte went missing on the way, which turns everything after it into
 * garbage. The end is looked at separately: when it happens near the end of a
 * chunk, the chunk as a whole is still mostly good. Only the last few words
 * (half of TAIL_WORDS) can still slip through.
 */
static bool lost_step(const uint8_t* data, size_t len)
{
    const size_t tail = TAIL_WORDS * SAMPLE_BYTES;
    if (count_bad(data, len) * 10 > len / SAMPLE_BYTES) return true;
    return len >= tail && count_bad(data + len - tail, tail) > TAIL_WORDS / 2;
}

//=========================================================================
static void* rx_thread(void* arg)
{
    caribou_smi_rp1_st* dev = arg;
    // The start of each chunk is preceded by the tail of the previous one, so
    // that every push is a whole number of samples.
    uint8_t buffer[SAMPLE_BYTES + DMA_CHUNK];
    size_t held = 0;
    int offset = -1;
    int tries = 0;
    int max_tries = ALIGN_TRIES;
    int realigns = 0;
    bool aligned = false;
    int old;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, &old);

    while (true)
    {
        // This waits for as long as the FPGA has nothing to send and takes no
        // timeout, so stopping cancels the thread. Only here, where it holds
        // no lock and nothing needs cleaning up.
        pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old);
        int ret = pio_sm_xfer_data(dev->pio, dev->sm, PIO_DIR_FROM_SM, DMA_CHUNK, buffer + SAMPLE_BYTES);
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);

        if (ret == -EINTR) continue;
        if (ret == -EOVERFLOW)
        {
            // Whole chunks were lost, which leaves the alignment as it was,
            // but the held bytes no longer belong to what follows.
            pthread_mutex_lock(&dev->mtx);
            dev->dropped++;
            pthread_mutex_unlock(&dev->mtx);
            held = 0;
            continue;
        }
        if (ret < 0)
        {
            ZF_LOGE("reading samples failed (%s)", strerror(-ret));
            pthread_mutex_lock(&dev->mtx);
            dev->error = ret;
            pthread_cond_signal(&dev->data_ready);
            pthread_mutex_unlock(&dev->mtx);
            return NULL;
        }

        uint8_t* data = buffer + SAMPLE_BYTES;
        size_t len = DMA_CHUNK;

        if (offset < 0)
        {
            // Normally 0, see align_fpga. If that found no samples to go by,
            // do it again now that there are some. This first chunk also
            // holds what the FPGA's FIFO had left over from before the start,
            // so it is not passed on.
            offset = caribou_smi_rp1_find_alignment(data, len);
            bool give_up = offset != 0 && ++tries >= max_tries;
            if (offset > 0 && (realigns == 0 || (give_up && realigns < MAX_REALIGNS)))
            {
                realign(dev);
                realigns++;
                // the kernel may still hold a ring full from before
                max_tries = DMA_CHUNKS + ALIGN_TRIES;
                tries = 0;
                offset = -1;
                continue;
            }
            if (offset != 0 && !give_up)
            {
                offset = -1;
                continue;
            }
            if (offset < 0)
            {
                ZF_LOGW("the received data doesn't look like samples");
                offset = 0;
                continue;
            }
            aligned = true;
            if (offset > 0)
            {
                ZF_LOGW("the FPGA is %d bytes out of step, samples may be doubled", offset);
            }
            continue;
        }

        if (!aligned)
        {
            // Given up on, but go on with whole samples as soon as there are any
            int found = caribou_smi_rp1_find_alignment(data, len);
            if (found >= 0)
            {
                held = 0;
                tries = 0;
                max_tries = ALIGN_TRIES;
                realigns = 0;
                offset = -1;
                if (found == 0)
                {
                    offset = 0;
                    aligned = true;
                }
                continue;
            }
        }

        if (held)
        {
            data -= held;
            len += held;
        }
        else
        {
            data += offset;
            len -= offset;
        }
        held = len % SAMPLE_BYTES;
        len -= held;

        // A byte lost on the way shifts everything after it. Report the gap
        // and find the samples again, instead of passing on garbage.
        if (aligned && lost_step(data, len))
        {
            ZF_LOGW("lost step with the FPGA, looking for the samples again");
            pthread_mutex_lock(&dev->mtx);
            dev->dropped++;
            pthread_mutex_unlock(&dev->mtx);
            realign(dev);
            realigns = 1;
            max_tries = DMA_CHUNKS + ALIGN_TRIES;
            aligned = false;
            offset = -1;
            tries = 0;
            held = 0;
            continue;
        }
        ring_push(dev, data, len);
        memcpy(buffer + SAMPLE_BYTES - held, data + len, held);
    }
}

//=========================================================================
caribou_smi_rp1_st* caribou_smi_rp1_open(void)
{
    caribou_smi_rp1_st* dev = calloc(1, sizeof(*dev));
    if (dev == NULL) return NULL;

    dev->ring = malloc(RING_SIZE);
    if (dev->ring == NULL)
    {
        ZF_LOGE("sample buffer allocation failed");
        free(dev);
        return NULL;
    }
    memset(dev->ring, 0, RING_SIZE);    // have the pages in place beforehand

    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&dev->data_ready, &attr);
    pthread_condattr_destroy(&attr);
    pthread_mutex_init(&dev->mtx, NULL);
    pthread_mutex_init(&dev->bus_mtx, NULL);

    caribou_smi_rp1_setup_ios();
    return dev;
}

//=========================================================================
void caribou_smi_rp1_close(caribou_smi_rp1_st* dev)
{
    if (dev == NULL) return;
    caribou_smi_rp1_stop(dev);
    pthread_cond_destroy(&dev->data_ready);
    pthread_mutex_destroy(&dev->mtx);
    pthread_mutex_destroy(&dev->bus_mtx);
    free(dev->ring);
    free(dev);
}

//=========================================================================
int caribou_smi_rp1_start(caribou_smi_rp1_st* dev, int channel)
{
    caribou_smi_rp1_stop(dev);

    io_utils_write_gpio(PIN_CHANNEL, channel ? 1 : 0);
    io_utils_write_gpio(PIN_DIR, 1);
    align_fpga();

    PIO pio = pio_open(0);
    if (PIO_IS_ERR(pio))
    {
        ZF_LOGE("couldn't open the PIO, /dev/pio0 (%s)", strerror(-PIO_ERR_VAL(pio)));
        caribou_smi_rp1_setup_ios();
        return -1;
    }
    pio_enable_fatal_errors(pio, false);

    const pio_program_t program = { .instructions = rx_instructions, .length = RX_LENGTH, .origin = -1 };
    int sm = pio_claim_unused_sm(pio, false);
    uint offs = sm < 0 ? PIO_ORIGIN_INVALID : pio_add_program(pio, &program);
    if (offs == PIO_ORIGIN_INVALID || pio_get_error(pio))
    {
        ZF_LOGE("no room left in the PIO, is another program using it?");
        caribou_smi_rp1_setup_ios();
        pio_close(pio);
        return -1;
    }

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_in_pins(&c, PIN_DATA);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, PIN_SOE);
    sm_config_set_in_shift(&c, true, true, 32);     // first byte lowest
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_wrap(&c, offs, offs + RX_LENGTH - 1);
    sm_config_set_clkdiv(&c, 1.0f);

    dev->pio = pio;
    dev->sm = sm;
    dev->prog_offs = offs;
    dev->config = c;
    dev->stopping = false;
    prepare_sm(dev);

    int ret = pio_sm_config_xfer_flags(pio, sm, PIO_DIR_FROM_SM, DMA_CHUNK, DMA_CHUNKS,
                                       PIO_DMA_CYCLIC | PIO_DMA_FORCE_HEAVY);
    if (ret < 0 || pio_get_error(pio))
    {
        ZF_LOGE("couldn't set up the sample DMA (%s), kernel 6.18.60 or later is needed", strerror(-ret));
        goto fail;
    }

    pthread_mutex_lock(&dev->mtx);
    dev->stopped = false;
    dev->written = dev->consumed = 0;
    dev->dropped = 0;
    dev->error = 0;
    pthread_mutex_unlock(&dev->mtx);

    ret = pthread_create(&dev->thread, NULL, rx_thread, dev);
    if (ret != 0)
    {
        ZF_LOGE("couldn't start the sample thread (%s)", strerror(ret));
        goto fail;
    }
    // Helps on a busy system. Needs a privilege, and works without.
    struct sched_param prio = { .sched_priority = 10 };
    pthread_setschedparam(dev->thread, SCHED_FIFO, &prio);

    dev->running = true;
    pio_sm_set_enabled(pio, sm, true);
    if (pio_get_error(pio))
    {
        ZF_LOGE("couldn't start the PIO");
        caribou_smi_rp1_stop(dev);
        return -1;
    }
    return 0;

fail:
    caribou_smi_rp1_setup_ios();
    pio_close(pio);
    return -1;
}

//=========================================================================
int caribou_smi_rp1_stop(caribou_smi_rp1_st* dev)
{
    if (!dev->running) return 0;

    pthread_mutex_lock(&dev->bus_mtx);
    dev->stopping = true;
    pio_sm_set_enabled(dev->pio, dev->sm, false);
    // Before the PIO lets go of the clock pin
    caribou_smi_rp1_setup_ios();
    pthread_mutex_unlock(&dev->bus_mtx);

    pthread_mutex_lock(&dev->mtx);
    dev->stopped = true;
    pthread_cond_broadcast(&dev->data_ready);
    pthread_mutex_unlock(&dev->mtx);

    pthread_cancel(dev->thread);
    pthread_join(dev->thread, NULL);
    pio_close(dev->pio);
    dev->running = false;
    return 0;
}

//=========================================================================
int caribou_smi_rp1_read(caribou_smi_rp1_st* dev, uint8_t* buffer, size_t len, uint32_t timeout_ms)
{
    len -= len % SAMPLE_BYTES;
    if (len > RING_SIZE / 2) len = RING_SIZE / 2;
    if (!dev->running || len == 0) return 0;

    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += timeout_ms / 1000;
    until.tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L)
    {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&dev->mtx);
    while (dev->written - dev->consumed < len && dev->error == 0 && !dev->stopped)
    {
        if (timeout_ms == 0) break;
        if (pthread_cond_timedwait(&dev->data_ready, &dev->mtx, &until) == ETIMEDOUT) break;
    }

    if (dev->stopped)
    {
        pthread_mutex_unlock(&dev->mtx);
        return 0;
    }

    size_t available = dev->written - dev->consumed;
    if (available < len)
    {
        if (available == 0 && dev->error != 0)
        {
            pthread_mutex_unlock(&dev->mtx);
            return -1;
        }
        len = available;
    }

    size_t pos = dev->consumed % RING_SIZE;
    size_t first = RING_SIZE - pos < len ? RING_SIZE - pos : len;
    memcpy(buffer, dev->ring + pos, first);
    memcpy(buffer + first, dev->ring, len - first);
    dev->consumed += len;
    pthread_mutex_unlock(&dev->mtx);
    return (int)len;
}

//=========================================================================
int caribou_smi_rp1_flush(caribou_smi_rp1_st* dev)
{
    pthread_mutex_lock(&dev->mtx);
    dev->consumed = dev->written;
    pthread_mutex_unlock(&dev->mtx);
    return 0;
}

//=========================================================================
uint32_t caribou_smi_rp1_get_dropped(caribou_smi_rp1_st* dev)
{
    pthread_mutex_lock(&dev->mtx);
    uint32_t dropped = dev->dropped;
    dev->dropped = 0;
    pthread_mutex_unlock(&dev->mtx);
    return dropped;
}

#else // CARIBOU_SMI_HAVE_PIOLIB

caribou_smi_rp1_st* caribou_smi_rp1_open(void)
{
    ZF_LOGE("built without PIO support: install libpio-dev and build again");
    return NULL;
}
void caribou_smi_rp1_close(caribou_smi_rp1_st* dev) { (void)dev; }
int caribou_smi_rp1_start(caribou_smi_rp1_st* dev, int channel) { (void)dev; (void)channel; return -1; }
int caribou_smi_rp1_stop(caribou_smi_rp1_st* dev) { (void)dev; return -1; }
int caribou_smi_rp1_read(caribou_smi_rp1_st* dev, uint8_t* buffer, size_t len, uint32_t timeout_ms)
{
    (void)dev; (void)buffer; (void)len; (void)timeout_ms;
    return -1;
}
int caribou_smi_rp1_flush(caribou_smi_rp1_st* dev) { (void)dev; return -1; }
uint32_t caribou_smi_rp1_get_dropped(caribou_smi_rp1_st* dev) { (void)dev; return 0; }

#endif // CARIBOU_SMI_HAVE_PIOLIB
