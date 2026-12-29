/**
 * GPIO access for boards whose header pins sit behind the RP1 I/O chip
 * (Raspberry Pi 5, Compute Module 5).
 *
 * The functions mirror the ones rpi.c provides for older boards and take the
 * same mode numbers (io_utils_alt_en), so io_utils.c can use either.
 */
#ifndef RP1_GPIO_H
#define RP1_GPIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RP1_GPIO_NUM_PINS   28
#define RP1_GPIO_MAP_SIZE   0x30000

/* true when running on a board that uses the RP1 (BCM2712 based) */
bool rp1_gpio_is_present(void);

/* maps the registers; success(0) / error(-1) */
int rp1_gpio_init(void);
void rp1_gpio_close(void);

/* uses an already mapped register block instead of the hardware (tests) */
void rp1_gpio_init_with_base(volatile uint32_t *base);

/* success(0) / error(-1), including modes that have no RP1 equivalent */
int rp1_gpio_config(int pin, int mode);
/* the mode number, or -1 when the pin has a function with no mode number */
int rp1_gpio_get_config(int pin);

int rp1_gpio_write(int pin, int value);
int rp1_gpio_read(int pin);

/* 0 = none, 1 = down, 2 = up */
int rp1_gpio_set_pull(int pin, int pull);

#ifdef __cplusplus
}
#endif

#endif /* RP1_GPIO_H */
