#!/usr/bin/env python3
"""Receive-only streaming check for a SoapySDR device.

Streams for a fixed time and reports the delivered sample rate and every read
error. Exits 0 when the stream passes, 1 when it fails, 2 when it can't start.
"""
import argparse
import sys
import time
from collections import Counter

import numpy as np
import SoapySDR
from SoapySDR import SOAPY_SDR_CS16, SOAPY_SDR_RX

CHANNEL = 0
BLOCK_SAMPLES = 32768
READ_TIMEOUT_US = 1_000_000
SETTLE_SECONDS = 1.0  # not measured: start-up of the stream
MAX_RATE_ERROR = 0.001  # 0.1 %, far above crystal tolerance


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("device", help="SoapySDR device string")
    parser.add_argument("--frequency", type=float, default=101.65e6, help="Hz")
    parser.add_argument("--rate", type=float, default=4e6, help="samples/s")
    parser.add_argument("--seconds", type=float, default=10.0)
    return parser.parse_args()


def measure(device, stream, seconds):
    """Return (samples, elapsed seconds, Counter of read error names)."""
    block = np.empty(2 * BLOCK_SAMPLES, np.int16)
    errors = Counter()

    settle_until = time.monotonic() + SETTLE_SECONDS
    while time.monotonic() < settle_until:
        device.readStream(stream, [block], BLOCK_SAMPLES, timeoutUs=READ_TIMEOUT_US)

    samples = 0
    start = time.monotonic()
    while time.monotonic() - start < seconds:
        result = device.readStream(
            stream, [block], BLOCK_SAMPLES, timeoutUs=READ_TIMEOUT_US
        )
        if result.ret > 0:
            samples += result.ret
        else:
            errors[SoapySDR.errToStr(result.ret)] += 1
    return samples, time.monotonic() - start, errors


def main():
    args = parse_args()
    try:
        device = SoapySDR.Device(args.device)
        device.setSampleRate(SOAPY_SDR_RX, CHANNEL, args.rate)
        device.setFrequency(SOAPY_SDR_RX, CHANNEL, args.frequency)
        stream = device.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16)
    except RuntimeError as error:
        print(f"FAIL: can't start: {error}", file=sys.stderr)
        return 2

    try:
        device.activateStream(stream)
        samples, elapsed, errors = measure(device, stream, args.seconds)
    finally:
        device.deactivateStream(stream)
        device.closeStream(stream)

    rate = samples / elapsed
    rate_error = abs(rate - args.rate) / args.rate
    passed = not errors and rate_error <= MAX_RATE_ERROR
    print(
        f"{'PASS' if passed else 'FAIL'}: {samples} samples in {elapsed:.1f} s, "
        f"{rate / 1e6:.4f} MSPS (asked for {args.rate / 1e6:.4f}), "
        f"read errors: {dict(errors) or 'none'}"
    )
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
