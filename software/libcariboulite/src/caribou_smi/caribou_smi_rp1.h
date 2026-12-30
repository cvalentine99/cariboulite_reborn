/*
 * High-speed sample bus path for boards without an SMI peripheral (Raspberry Pi 5, CM5).
 *
 * An RP1 PIO state machine clocks the FPGA's sample bus on the same header
 * pins the SMI uses on older boards, and cyclic DMA moves the words to/from memory.
 * Half-duplex: RX (FPGA -> Pi) and TX (Pi -> FPGA) never drive the data pins at the
 * same time; caribou_smi_rp1_setup_ios() always returns GPIO 8..15 to inputs.
 */
#ifndef __CARIBOU_SMI_RP1_H__
#define __CARIBOU_SMI_RP1_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the largest read/write worth asking for in one go, in bytes (8 ms at 4 MSPS) */
#define CARIBOU_SMI_RP1_BATCH_LEN   (128 * 1024)

typedef struct caribou_smi_rp1 caribou_smi_rp1_st;

/* puts the bus pins in their idle state (GPIO 8..15 = input, SOE/SWE = high, DIR = low) */
void caribou_smi_rp1_setup_ios(void);

/* NULL on error */
caribou_smi_rp1_st* caribou_smi_rp1_open(void);
void caribou_smi_rp1_close(caribou_smi_rp1_st* dev);

/* channel: 0 = 900 MHz, 1 = 2.4 GHz; success(0) / error(-1) */
int caribou_smi_rp1_start(caribou_smi_rp1_st* dev, int channel);
/* Caller MUST set FPGA SMI direction = 0 (Hi-Z) before calling caribou_smi_rp1_start_tx */
int caribou_smi_rp1_start_tx(caribou_smi_rp1_st* dev, int channel);
int caribou_smi_rp1_stop(caribou_smi_rp1_st* dev);

/*
 * Waits until len bytes are available or the time is up, then returns what
 * there is: a whole number of samples in bytes, 0 on timeout, -1 on error.
 */
int caribou_smi_rp1_read(caribou_smi_rp1_st* dev, uint8_t* buffer, size_t len, uint32_t timeout_ms);

/*
 * Queues pre-framed 4-byte SMI TX samples for transmission.
 * Waits up to timeout_ms for ring buffer space (0 = non-blocking).
 * Returns a whole number of sample bytes written, 0 on timeout, -1 on error.
 */
int caribou_smi_rp1_write(caribou_smi_rp1_st* dev, const uint8_t* buffer, size_t len, uint32_t timeout_ms);

/*
 * Marks the end of a TX burst so trailing idle frames (TXC=0) ramp down the PA
 * cleanly without incrementing TX underrun counters. When drain_timeout_ms > 0,
 * blocks until queued samples have passed through the RP1 DMA ring (or timeout).
 */
int caribou_smi_rp1_end_tx_burst(caribou_smi_rp1_st* dev, uint32_t drain_timeout_ms);

/* discards everything buffered in the userspace ring */
int caribou_smi_rp1_flush(caribou_smi_rp1_st* dev);

/* times RX data was lost because the host was late, since the last call */
uint32_t caribou_smi_rp1_get_dropped(caribou_smi_rp1_st* dev);

/* times TX ran dry mid-burst (or cyclic DMA wrapped), since the last call */
uint32_t caribou_smi_rp1_get_tx_underruns(caribou_smi_rp1_st* dev);

/*
 * The byte offset (0-3) at which the buffer holds whole samples,
 * or -1 if it doesn't look like samples at any offset.
 */
int caribou_smi_rp1_find_alignment(const uint8_t* buffer, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* __CARIBOU_SMI_RP1_H__ */
