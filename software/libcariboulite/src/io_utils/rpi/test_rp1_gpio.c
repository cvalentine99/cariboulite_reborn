/*
 * Tests for rp1_gpio.c
 *
 *   gcc -Wall -I../.. -o test_rp1_gpio test_rp1_gpio.c rp1_gpio.c ../../zf_log/zf_log.c
 *
 *   ./test_rp1_gpio        checks register use against a memory block; runs anywhere
 *   ./test_rp1_gpio --hw   drives and reads the real pins of a Pi 5 / CM5.
 *                          Nothing may be connected to the header.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "rp1_gpio.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static uint32_t regs[RP1_GPIO_MAP_SIZE / 4];
#define R(off) regs[(off) / 4]

static void test_registers(void)
{
    rp1_gpio_init_with_base(regs);

    // pin 18: CTRL at 0x94, PAD at 0x2004c, bit 18
    const uint32_t bit = 1u << 18;
    R(0x94) = 0xF000F01F;       // no function, both overrides set, unrelated bits set
    R(0x2004c) = 0x96;          // output disabled, input off, pull down, unrelated bits

    CHECK(rp1_gpio_config(18, 1) == 0);
    CHECK(R(0x12004) == bit);                   // OE set alias
    CHECK(R(0x13004) == 0);                     // OE clear alias untouched
    CHECK(R(0x94) == 0xF0000005);               // GPIO function, overrides cleared, rest kept
    CHECK(R(0x2004c) == 0x56);                  // driver on, input on, rest kept

    CHECK(rp1_gpio_config(18, 0) == 0);
    CHECK(R(0x13004) == bit);                   // OE clear alias

    R(0x10004) = bit; CHECK(rp1_gpio_get_config(18) == 1);
    R(0x10004) = 0;   CHECK(rp1_gpio_get_config(18) == 0);

    CHECK(rp1_gpio_config(18, 3) == 0);         // SPI1
    CHECK((R(0x94) & 0x1f) == 0);
    CHECK(rp1_gpio_get_config(18) == 3);

    CHECK(rp1_gpio_write(18, 1) == 0 && R(0x12000) == bit && R(0x13000) == 0);
    CHECK(rp1_gpio_write(18, 0) == 0 && R(0x13000) == bit);
    R(0x10008) = bit;  CHECK(rp1_gpio_read(18) == 1);
    R(0x10008) = ~bit; CHECK(rp1_gpio_read(18) == 0);

    CHECK(rp1_gpio_set_pull(18, 2) == 0 && R(0x2004c) == 0x5a);
    CHECK(rp1_gpio_set_pull(18, 1) == 0 && R(0x2004c) == 0x56);
    CHECK(rp1_gpio_set_pull(18, 0) == 0 && R(0x2004c) == 0x52);

    // refused, without touching the pin
    R(0x44) = 0x1f;                             // pin 8 CTRL
    CHECK(rp1_gpio_config(8, 5) == -1);         // SMI
    CHECK(rp1_gpio_config(8, 3) == -1);         // SPI1 on a pin that doesn't have it
    CHECK(R(0x44) == 0x1f);
    CHECK(rp1_gpio_config(28, 1) == -1);
    CHECK(rp1_gpio_config(-1, 1) == -1);
    CHECK(rp1_gpio_set_pull(18, 3) == -1);
    rp1_gpio_close();
    CHECK(rp1_gpio_write(18, 1) == -1);         // not initialized
}

static void test_hardware(void)
{
    // every pin the HAT's control side uses
    static const int pins[] = {4, 5, 16, 17, 18, 19, 20, 21, 22, 23, 26, 27};
    const int n = sizeof(pins) / sizeof(pins[0]);

    if (!rp1_gpio_is_present()) { printf("not a Pi 5 / CM5\n"); failures++; return; }
    if (access("/proc/device-tree/hat", F_OK) == 0) { printf("a HAT is fitted - refusing\n"); failures++; return; }
    if (rp1_gpio_init() != 0) { failures++; return; }

    for (int i = 0; i < n; i++)
    {
        int p = pins[i], before = failures;
        rp1_gpio_config(p, 0);
        rp1_gpio_set_pull(p, 2); usleep(100); CHECK(rp1_gpio_read(p) == 1);
        rp1_gpio_set_pull(p, 1); usleep(100); CHECK(rp1_gpio_read(p) == 0);
        rp1_gpio_write(p, 0);
        rp1_gpio_config(p, 1); CHECK(rp1_gpio_get_config(p) == 1);
        for (int k = 0; k < 1000; k++) { rp1_gpio_write(p, k & 1); if (rp1_gpio_read(p) != (k & 1)) { CHECK(!"readback"); break; } }
        // no neighbour may follow this pin
        rp1_gpio_write(p, 1);
        for (int j = 0; j < i; j++) CHECK(rp1_gpio_read(pins[j]) == 0);
        rp1_gpio_config(p, 0); usleep(100); CHECK(rp1_gpio_read(p) == 0);
        printf("GPIO %2d %s\n", p, failures == before ? "ok" : "FAILED");
    }

    struct timespec a, b;
    rp1_gpio_config(21, 1);
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int k = 0; k < 100000; k++) rp1_gpio_write(21, k & 1);
    clock_gettime(CLOCK_MONOTONIC, &b);
    rp1_gpio_config(21, 0);
    printf("one pin write: %.0f ns\n", ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 1e5);
    rp1_gpio_close();
}

int main(int argc, char **argv)
{
    test_registers();
    if (argc > 1 && strcmp(argv[1], "--hw") == 0) test_hardware();
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
