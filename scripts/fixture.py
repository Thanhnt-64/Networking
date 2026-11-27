#!/usr/bin/env python3
"""Generate repeatable RTCM-framed data for transport and framing tests."""

import pathlib
import sys


def rtcm_frame(message_type: int, sample: int) -> bytes:
    payload = bytes((message_type >> 4, (message_type & 15) << 4, sample))
    frame = bytes((0xD3, 0, len(payload))) + payload
    crc = 0
    for byte in frame:
        crc ^= byte << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return frame + crc.to_bytes(3, "big")


if __name__ == "__main__":
    pathlib.Path(sys.argv[1]).write_bytes(
        b"".join(rtcm_frame(4095, number) for number in range(1, 5))
    )
