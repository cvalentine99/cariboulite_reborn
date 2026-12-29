/* The parts of piolib that caribou_smi_rp1.c uses, simulated by test_caribou_smi_rp1.c */
#include <stdbool.h>
#include <stdint.h>
typedef unsigned int uint;
typedef struct sim *PIO;
typedef struct { const uint16_t *instructions; uint8_t length; int8_t origin; } pio_program_t;
typedef struct { uint in_base, sideset_base, wrap_target, wrap; } pio_sm_config;
enum { PIO_FIFO_JOIN_RX = 2 };
enum { PIO_DIR_FROM_SM = 1 };
enum { PIO_DMA_FORCE_HEAVY = 2, PIO_DMA_CYCLIC = 4 };
#define PIO_ORIGIN_INVALID ((uint)~1)
#define PIO_IS_ERR(x) ((uintptr_t)(x) >= (uintptr_t)-200)
#define PIO_ERR_VAL(x) ((int)(uintptr_t)(x))
PIO pio_open(uint idx);
void pio_close(PIO pio);
void pio_enable_fatal_errors(PIO pio, bool on);
bool pio_get_error(PIO pio);
int pio_claim_unused_sm(PIO pio, bool required);
uint pio_add_program(PIO pio, const pio_program_t *p);
pio_sm_config pio_get_default_sm_config(void);
void sm_config_set_in_pins(pio_sm_config *c, uint pin);
void sm_config_set_sideset(pio_sm_config *c, uint bits, bool opt, bool pindirs);
void sm_config_set_sideset_pins(pio_sm_config *c, uint pin);
void sm_config_set_in_shift(pio_sm_config *c, bool right, bool autopush, uint threshold);
void sm_config_set_fifo_join(pio_sm_config *c, int join);
void sm_config_set_wrap(pio_sm_config *c, uint target, uint wrap);
void sm_config_set_clkdiv(pio_sm_config *c, float div);
void pio_sm_init(PIO pio, uint sm, uint pc, const pio_sm_config *c);
void pio_sm_set_pins_with_mask(PIO pio, uint sm, uint32_t values, uint32_t mask);
void pio_sm_set_consecutive_pindirs(PIO pio, uint sm, uint base, uint count, bool out);
void pio_gpio_init(PIO pio, uint pin);
int pio_sm_config_xfer_flags(PIO pio, uint sm, uint dir, uint size, uint count, uint flags);
int pio_sm_xfer_data(PIO pio, uint sm, uint dir, uint bytes, void *data);
void pio_sm_set_enabled(PIO pio, uint sm, bool on);
