#!/usr/bin/env python3
"""Live RF, Multi-Rate, Multi-Format, DSP & Overflow Qualification Oracle for CaribouLite."""
import os
import sys
import time
import numpy as np
import SoapySDR
from SoapySDR import (
    SOAPY_SDR_RX,
    SOAPY_SDR_CS16,
    SOAPY_SDR_CS12,
    SOAPY_SDR_CS8,
    SOAPY_SDR_CF32,
    SOAPY_SDR_CF64,
    SOAPY_SDR_HAS_TIME,
    SOAPY_SDR_OVERFLOW,
    SOAPY_SDR_TIMEOUT,
)


def measure_rate(dev, fmt, rate, seconds=3.0):
    dev.setSampleRate(SOAPY_SDR_RX, 0, rate)
    actual_rate = dev.getSampleRate(SOAPY_SDR_RX, 0)
    st = dev.setupStream(SOAPY_SDR_RX, fmt)
    mtu = dev.getStreamMTU(st)
    if fmt == SOAPY_SDR_CS16:
        buf = np.empty(2 * mtu, dtype=np.int16)
    elif fmt == SOAPY_SDR_CS12:
        buf = np.empty(3 * mtu, dtype=np.uint8)
    elif fmt == SOAPY_SDR_CS8:
        buf = np.empty(2 * mtu, dtype=np.int8)
    elif fmt == SOAPY_SDR_CF32:
        buf = np.empty(mtu, dtype=np.complex64)
    else:
        buf = np.empty(mtu, dtype=np.complex128)

    dev.activateStream(st)
    # settle 0.5 s
    t_settle = time.monotonic() + 0.5
    while time.monotonic() < t_settle:
        dev.readStream(st, [buf], mtu, timeoutUs=500000)

    total = 0
    errors = 0
    ts_monotonic = True
    prev_ts = -1
    t0 = time.monotonic()
    while time.monotonic() - t0 < seconds:
        sr = dev.readStream(st, [buf], mtu, timeoutUs=500000)
        if sr.ret > 0:
            total += sr.ret
            if not (sr.flags & SOAPY_SDR_HAS_TIME) or (prev_ts >= 0 and sr.timeNs <= prev_ts):
                ts_monotonic = False
            prev_ts = sr.timeNs
        else:
            errors += 1
    dt = time.monotonic() - t0
    dev.deactivateStream(st)
    dev.closeStream(st)

    meas_rate = total / dt
    rel_err = abs(meas_rate - actual_rate) / actual_rate
    bpe = SoapySDR.formatToSize(fmt)
    mbps = (meas_rate * bpe) / 1e6
    ok = (errors == 0) and (rel_err <= 0.005) and ts_monotonic
    print(
        f"[{'PASS' if ok else 'FAIL'}] RATE {fmt:4s} @{actual_rate/1e6:6.3f} MSPS (mtu={mtu:5d}): "
        f"meas={meas_rate/1e6:6.4f} MSPS (err={rel_err*100:.3f}%) wire={mbps:5.2f} MB/s "
        f"errors={errors} ts_mono={ts_monotonic}"
    )
    return ok


def capture_cf32(dev, freq, rate=4e6, gain=40.0, dc_cancel=False, iq_swap=False):
    dev.setSampleRate(SOAPY_SDR_RX, 0, rate)
    dev.setGainMode(SOAPY_SDR_RX, 0, False)
    dev.setGain(SOAPY_SDR_RX, 0, gain)
    dev.setDCOffsetMode(SOAPY_SDR_RX, 0, dc_cancel)
    dev.writeSetting("iq_swap", "true" if iq_swap else "false")
    dev.setFrequency(SOAPY_SDR_RX, 0, freq)

    st = dev.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32)
    mtu = dev.getStreamMTU(st)
    buf = np.empty(mtu, dtype=np.complex64)
    dev.activateStream(st)
    # settle 8 blocks (~32 ms) so DC blocker converges if enabled
    for _ in range(8):
        dev.readStream(st, [buf], mtu, timeoutUs=500000)
    sr = dev.readStream(st, [buf], mtu, timeoutUs=500000)
    rssi = dev.readSensor(SOAPY_SDR_RX, 0, "RSSI")
    pll_mod = dev.readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM")
    pll_mix = (
        dev.readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MIXER")
        if "PLL_LOCK_MIXER" in dev.listSensors(SOAPY_SDR_RX, 0)
        else "n/a"
    )
    dev.deactivateStream(st)
    dev.closeStream(st)
    return buf[: sr.ret].copy() if sr.ret > 0 else np.array([], dtype=np.complex64), rssi, pll_mod, pll_mix


def peak_offset_khz(x, rate):
    x0 = x - np.mean(x)
    win = np.hanning(len(x0))
    spec = 20 * np.log10(np.abs(np.fft.fftshift(np.fft.fft(x0 * win))) / (len(x0) / 2) + 1e-12)
    med = float(np.median(spec))
    idx = int(np.argmax(spec))
    freqs = np.fft.fftshift(np.fft.fftfreq(len(x0), 1.0 / rate))
    return float(freqs[idx] / 1e3), float(spec[idx]), med, float(spec[idx] - med)


def main():
    all_ok = True
    dev = SoapySDR.Device("driver=Cariboulite,channel=HiF")
    print("=== DEVICE PROVENANCE ===")
    print("HW Key:", dev.getHardwareKey(), "HW Info:", dict(dev.getHardwareInfo()))
    print("Device Sensors:", {k: dev.readSensor(k) for k in dev.listSensors()})

    print("\n=== 1. MULTI-RATE & MULTI-FORMAT THROUGHPUT (ZERO-DROP CHECK) ===")
    dev.setFrequency(SOAPY_SDR_RX, 0, 100e6)
    for fmt, rate in [
        (SOAPY_SDR_CS16, 4e6),
        (SOAPY_SDR_CS12, 4e6),
        (SOAPY_SDR_CS8, 4e6),
        (SOAPY_SDR_CF32, 4e6),
        (SOAPY_SDR_CS16, 2e6),
        (SOAPY_SDR_CS16, 4e6 / 3.0),
        (SOAPY_SDR_CS16, 1e6),
        (SOAPY_SDR_CS16, 400e3),
    ]:
        if not measure_rate(dev, fmt, rate, seconds=2.5):
            all_ok = False

    print("\n=== 2. LIVE RF SPECTRUM, PLL LOCK & I/Q SWAP VERIFICATION ===")
    # Live RF physical check: iq_swap must invert the frequency sign of the strongest off-DC tone!
    x_norm, rssi_n, mod_n, mix_n = capture_cf32(dev, 433.92e6, rate=4e6, gain=40.0, dc_cancel=False, iq_swap=False)
    x_swap, rssi_s, mod_s, mix_s = capture_cf32(dev, 433.92e6, rate=4e6, gain=40.0, dc_cancel=False, iq_swap=True)
    dev.writeSetting("iq_swap", "false")
    off_n, pk_n, fl_n, snr_n = peak_offset_khz(x_norm, 4e6)
    off_s, pk_s, fl_s, snr_s = peak_offset_khz(x_swap, 4e6)
    swap_ok = (len(x_norm) > 0 and len(x_swap) > 0 and snr_n > 15.0 and abs(off_n + off_s) < 5.0 and abs(off_n) > 50.0)
    print(
        f"[{'PASS' if swap_ok else 'FAIL'}] LIVE_IQ_SWAP @433.92MHz: "
        f"normal={off_n:+.1f}kHz(SNR={snr_n:.1f}dB) swapped={off_s:+.1f}kHz(SNR={snr_s:.1f}dB) "
        f"RSSI={rssi_n}dBm PLL=({mod_n},{mix_n})"
    )
    if not swap_ok:
        all_ok = False

    # Live DC cancel check across HiF regions (100M upconv, 2440M bypass, 3500M downconv, 5800M downconv)
    for freq, exp_mix in [(100e6, "true"), (2440e6, "false"), (3500e6, "true"), (5800e6, "true")]:
        x_dc_off, rssi, pmod, pmix = capture_cf32(dev, freq, rate=4e6, gain=40.0, dc_cancel=False)
        x_dc_on, _, _, _ = capture_cf32(dev, freq, rate=4e6, gain=40.0, dc_cancel=True)
        dc_off = float(abs(np.mean(x_dc_off)))
        dc_on = float(abs(np.mean(x_dc_on)))
        iq_bal = float(np.std(x_dc_off.real) / (np.std(x_dc_off.imag) + 1e-12))
        ok = (pmod == "true" and pmix == exp_mix and 0.90 <= iq_bal <= 1.10 and dc_on <= max(dc_off + 1e-4, 5e-4))
        print(
            f"[{'PASS' if ok else 'FAIL'}] RF_BAND {freq/1e6:7.2f}MHz: RSSI={rssi}dBm "
            f"PLL=({pmod},{pmix}) I/Q={iq_bal:.3f} |DC| off={dc_off:.5f} on={dc_on:.5f}"
        )
        if not ok:
            all_ok = False
    dev.setDCOffsetMode(SOAPY_SDR_RX, 0, False)

    print("\n=== 3. OVERFLOW & ASYNC readStreamStatus POSITIVE CONTROL ===")
    dev.setSampleRate(SOAPY_SDR_RX, 0, 4e6)
    dev.setFrequency(SOAPY_SDR_RX, 0, 100e6)
    drops_before = int(dev.readSensor("RX_DROPPED_CHUNKS"))
    st = dev.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16)
    mtu = dev.getStreamMTU(st)
    buf = np.empty(2 * mtu, dtype=np.int16)
    dev.activateStream(st)
    # Intentionally stall >350 ms (>262 ms RP1 ring depth!) to induce a deterministic overflow
    time.sleep(0.45)
    saw_ovf = False
    for _ in range(10):
        sr = dev.readStream(st, [buf], mtu, timeoutUs=200000)
        if sr.ret == SOAPY_SDR_OVERFLOW:
            saw_ovf = True
            break
    status_sr = dev.readStreamStatus(st, timeoutUs=50000)
    drops_after = int(dev.readSensor("RX_DROPPED_CHUNKS"))
    dev.deactivateStream(st)
    dev.closeStream(st)
    ovf_ok = saw_ovf and (status_sr.ret == SOAPY_SDR_OVERFLOW) and (drops_after > drops_before)
    print(
        f"[{'PASS' if ovf_ok else 'FAIL'}] OVERFLOW_POSITIVE_CONTROL: "
        f"readStream_ovf={saw_ovf} status_ret={SoapySDR.errToStr(status_sr.ret)} "
        f"RX_DROPPED_CHUNKS={drops_before}->{drops_after}"
    )
    if not ovf_ok:
        all_ok = False

    del dev
    print(f"\n=== RF & STREAM ORACLE RESULT: {'PASS' if all_ok else 'FAIL'} ===")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
