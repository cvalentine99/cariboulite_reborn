#ifndef ZF_LOG_LEVEL
    #define ZF_LOG_LEVEL ZF_LOG_VERBOSE
#endif
#define ZF_LOG_DEF_SRCLOC ZF_LOG_SRCLOC_LONG
#define ZF_LOG_TAG "RP1_GPIO"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "zf_log/zf_log.h"
#include "rp1_gpio.h"

/*
 * Register layout as used by the kernel (drivers/pinctrl/pinctrl-rp1.c) and
 * Raspberry Pi's pinctrl tool. /dev/gpiomem0 covers these three blocks.
 */
#define RP1_IO_BANK0            0x00000
#define RP1_SYS_RIO0            0x10000
#define RP1_PADS_BANK0          0x20000

/* write-only aliases that change just the bits written as 1 */
#define RP1_SET                 0x2000
#define RP1_CLR                 0x3000

#define RP1_CTRL(pin)           (RP1_IO_BANK0 + (pin) * 8 + 4)
#define RP1_CTRL_FUNCSEL_MASK   0x0000001f
#define RP1_CTRL_OUTOVER_MASK   0x00003000
#define RP1_CTRL_OEOVER_MASK    0x0000c000

#define RP1_RIO_OUT             (RP1_SYS_RIO0 + 0x0)
#define RP1_RIO_OE              (RP1_SYS_RIO0 + 0x4)
#define RP1_RIO_IN              (RP1_SYS_RIO0 + 0x8)

#define RP1_PAD(pin)            (RP1_PADS_BANK0 + 4 + (pin) * 4)
#define RP1_PAD_PULL_LSB        2
#define RP1_PAD_PULL_MASK       0x0000000c
#define RP1_PAD_IN_ENABLE       0x00000040
#define RP1_PAD_OUT_DISABLE     0x00000080

#define RP1_FUNC_SPI1           0       /* GPIO 16-21 only */
#define RP1_FUNC_GPIO           5

/* io_utils_alt_en values, which are the GPFSEL codes of the older chips */
#define MODE_IN                 0
#define MODE_OUT                1
#define MODE_ALT4               3       /* SPI1 on GPIO 16-21 */

static volatile uint32_t *rp1_base = NULL;
static bool rp1_mapped = false;

//=============================================================================
static inline uint32_t reg_read(uint32_t offset)
{
    return rp1_base[offset / 4];
}

static inline void reg_write(uint32_t offset, uint32_t value)
{
    rp1_base[offset / 4] = value;
}

static bool pin_ok(int pin)
{
    if (rp1_base == NULL)
    {
        ZF_LOGE("RP1 GPIO is not initialized");
        return false;
    }
    if (pin < 0 || pin >= RP1_GPIO_NUM_PINS)
    {
        ZF_LOGE("illegal pin %d", pin);
        return false;
    }
    return true;
}

//=============================================================================
bool rp1_gpio_is_present(void)
{
    static const char soc[] = "brcm,bcm2712";
    char compatible[256];

    FILE *f = fopen("/proc/device-tree/compatible", "r");
    if (f == NULL) return false;
    size_t len = fread(compatible, 1, sizeof(compatible) - 1, f);
    fclose(f);
    compatible[len] = '\0';

    // a list of zero-terminated strings
    for (size_t i = 0; i < len; i += strlen(&compatible[i]) + 1)
    {
        if (strcmp(&compatible[i], soc) == 0) return true;
    }
    return false;
}

//=============================================================================
int rp1_gpio_init(void)
{
    if (rp1_base != NULL) return 0;

    int fd = open("/dev/gpiomem0", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0)
    {
        ZF_LOGE("couldn't open /dev/gpiomem0 (%s)", strerror(errno));
        return -1;
    }

    void *map = mmap(NULL, RP1_GPIO_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int err = errno;
    close(fd);
    if (map == MAP_FAILED)
    {
        ZF_LOGE("couldn't map /dev/gpiomem0 (%s)", strerror(err));
        return -1;
    }

    rp1_base = (volatile uint32_t *)map;
    rp1_mapped = true;
    return 0;
}

void rp1_gpio_init_with_base(volatile uint32_t *base)
{
    rp1_base = base;
    rp1_mapped = false;
}

void rp1_gpio_close(void)
{
    if (rp1_mapped) munmap((void *)rp1_base, RP1_GPIO_MAP_SIZE);
    rp1_base = NULL;
    rp1_mapped = false;
}

//=============================================================================
int rp1_gpio_config(int pin, int mode)
{
    uint32_t func;

    if (!pin_ok(pin)) return -1;

    if (mode == MODE_IN || mode == MODE_OUT)
    {
        func = RP1_FUNC_GPIO;
    }
    else if (mode == MODE_ALT4 && pin >= 16 && pin <= 21)
    {
        func = RP1_FUNC_SPI1;
    }
    else
    {
        // e.g. SMI, which the RP1 does not have
        ZF_LOGE("pin %d: mode %d has no equivalent on this board", pin, mode);
        return -1;
    }

    // Settle the output driver before the pin is handed over to it
    if (mode == MODE_OUT)     reg_write(RP1_RIO_OE + RP1_SET, 1u << pin);
    else if (mode == MODE_IN) reg_write(RP1_RIO_OE + RP1_CLR, 1u << pin);

    uint32_t pad = reg_read(RP1_PAD(pin));
    pad |= RP1_PAD_IN_ENABLE;
    pad &= ~RP1_PAD_OUT_DISABLE;
    reg_write(RP1_PAD(pin), pad);

    uint32_t ctrl = reg_read(RP1_CTRL(pin));
    ctrl &= ~(RP1_CTRL_FUNCSEL_MASK | RP1_CTRL_OUTOVER_MASK | RP1_CTRL_OEOVER_MASK);
    ctrl |= func;
    reg_write(RP1_CTRL(pin), ctrl);
    (void)reg_read(RP1_CTRL(pin));
    return 0;
}

//=============================================================================
int rp1_gpio_get_config(int pin)
{
    if (!pin_ok(pin)) return -1;

    uint32_t func = reg_read(RP1_CTRL(pin)) & RP1_CTRL_FUNCSEL_MASK;
    if (func == RP1_FUNC_GPIO)
    {
        return (reg_read(RP1_RIO_OE) >> pin) & 1 ? MODE_OUT : MODE_IN;
    }
    if (func == RP1_FUNC_SPI1 && pin >= 16 && pin <= 21) return MODE_ALT4;
    return -1;
}

//=============================================================================
int rp1_gpio_write(int pin, int value)
{
    if (!pin_ok(pin)) return -1;

    reg_write(RP1_RIO_OUT + (value ? RP1_SET : RP1_CLR), 1u << pin);

    // The RP1 is behind PCIe, where writes are queued. Reading back waits for
    // this one to arrive, so consecutive edges of a bit-banged bus can't bunch
    // up, however fast the CPU runs.
    (void)reg_read(RP1_RIO_OUT);
    return 0;
}

//=============================================================================
int rp1_gpio_read(int pin)
{
    if (!pin_ok(pin)) return -1;
    return (reg_read(RP1_RIO_IN) >> pin) & 1;
}

//=============================================================================
int rp1_gpio_set_pull(int pin, int pull)
{
    if (!pin_ok(pin)) return -1;
    if (pull < 0 || pull > 2)
    {
        ZF_LOGE("illegal pull value %d", pull);
        return -1;
    }

    uint32_t pad = reg_read(RP1_PAD(pin));
    pad = (pad & ~RP1_PAD_PULL_MASK) | ((uint32_t)pull << RP1_PAD_PULL_LSB);
    reg_write(RP1_PAD(pin), pad);
    (void)reg_read(RP1_PAD(pin));
    return 0;
}
