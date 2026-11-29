#!/usr/bin/env python3
"""Extract ResQWave CSI2 hex CSV records from an ESP-IDF serial log into NPZ."""
from __future__ import annotations

import argparse
import csv
from pathlib import Path
import sys

import numpy as np


def parse_log(path: Path):
    rows = []
    malformed = 0
    with path.open("r", encoding="utf-8", errors="replace") as handle:
        for raw_line in handle:
            line = raw_line.strip()
            if not line.startswith("CSI2,"):
                continue
            parts = line.split(",", 13)
            if len(parts) != 14:
                malformed += 1
                continue
            try:
                tag, node, index, local_us, driver_ts, rssi, noise, channel, cwb, rate, sig_len, csi_len, first_invalid, data_hex = parts
                data = bytes.fromhex(data_hex.strip())
                expected_len = int(csi_len)
                if len(data) != expected_len:
                    malformed += 1
                    continue
                rows.append((
                    node, int(index), int(local_us), int(driver_ts), int(rssi),
                    int(noise), int(channel), int(cwb), int(rate), int(sig_len),
                    expected_len, int(first_invalid), data,
                ))
            except (ValueError, TypeError):
                malformed += 1

    return rows, malformed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="Text file captured from idf.py monitor")
    parser.add_argument("output", type=Path, nargs="?", help="Output .npz (default: input name + _csi.npz)")
    args = parser.parse_args()

    if not args.input.is_file():
        print(f"Input file not found: {args.input}", file=sys.stderr)
        return 2

    rows, malformed = parse_log(args.input)
    if not rows:
        print("No valid CSI2 rows found. Check that the serial log contains CSI2 records.", file=sys.stderr)
        return 1

    output = args.output or args.input.with_name(args.input.stem + "_csi.npz")
    max_len = max(len(row[12]) for row in rows)
    raw = np.zeros((len(rows), max_len), dtype=np.uint8)
    lengths = np.zeros(len(rows), dtype=np.uint16)
    for i, row in enumerate(rows):
        blob = np.frombuffer(row[12], dtype=np.uint8)
        raw[i, :len(blob)] = blob
        lengths[i] = len(blob)

    np.savez_compressed(
        output,
        node=np.asarray([r[0] for r in rows]),
        index=np.asarray([r[1] for r in rows], dtype=np.uint32),
        local_us=np.asarray([r[2] for r in rows], dtype=np.int64),
        driver_timestamp=np.asarray([r[3] for r in rows], dtype=np.uint32),
        rssi=np.asarray([r[4] for r in rows], dtype=np.int8),
        noise_floor=np.asarray([r[5] for r in rows], dtype=np.int8),
        channel=np.asarray([r[6] for r in rows], dtype=np.uint8),
        bandwidth_code=np.asarray([r[7] for r in rows], dtype=np.uint8),
        rate=np.asarray([r[8] for r in rows], dtype=np.uint8),
        signal_length=np.asarray([r[9] for r in rows], dtype=np.uint16),
        csi_len=lengths,
        first_word_invalid=np.asarray([r[11] for r in rows], dtype=np.uint8),
        csi_bytes=raw,
    )
    print(f"Saved {len(rows)} CSI samples to {output}")
    if malformed:
        print(f"Skipped {malformed} malformed CSI2 rows")
    print("Note: csi_bytes stores raw signed-byte CSI data; each subcarrier is imag then real.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
