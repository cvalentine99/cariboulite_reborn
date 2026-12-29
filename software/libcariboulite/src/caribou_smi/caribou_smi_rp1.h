/*
 * Receive path for boards without an SMI peripheral (Raspberry Pi 5, CM5).
 *
 * An RP1 PIO state machine clocks the FPGA's sample bus on the same header
 * pins the SMI uses on older boards, and cyclic DMA moves the words to memory.
 * Receive only: nothing here ever drives the data pins.
 */
#ifndef __CARIBOU_SMI_RP1_H__
#define __CARIBOU_SMI_RP1_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the largest read worth asking for in one go, in bytes (8 ms at 4 MSPS) */
#define CARIBOU_SMI_RP1_BATCH_LEN   (128 * 1024)

typedef struct caribou_smi_rp1 caribou_smi_rp1_st;

/* puts the bus pins in their idle state */
void caribou_smi_rp1_setup_ios(void);

/* NULL on error */
caribou_smi_rp1_st* caribou_smi_rp1_open(void);
void caribou_smi_rp1_close(caribou_smi_rp1_st* dev);

/* channel: 0 = 900 MHz, 1 = 2.4 GHz; success(0) / error(-1) */
int caribou_smi_rp1_start(caribou_smi_rp1_st* dev, int channel);
int caribou_smi_rp1_stop(caribou_smi_rp1_st* dev);

/*
 * Waits until len bytes are available or the time is up, then returns what
 * there is: a whole number of samples in bytes, 0 on timeout, -1 on error.
 */
int caribou_smi_rp1_read(caribou_smi_rp1_st* dev, uint8_t* buffer, size_t len, uint32_t timeout_ms);

/* discards everything received so far */
int caribou_smi_rp1_flush(caribou_smi_rp1_st* dev);

/* times data was lost because the host was late, since the last call */
uint32_t caribou_smi_rp1_get_dropped(caribou_smi_rp1_st* dev);

/*
 * The byte offset (0-3) at which the buffer holds whole samples,
 * or -1 if it doesn't look like samples at any offset.
 */
int caribou_smi_rp1_find_alignment(const uint8_t* buffer, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* __CARIBOU_SMI_RP1_H__ */
