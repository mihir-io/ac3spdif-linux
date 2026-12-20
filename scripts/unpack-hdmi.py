#!/usr/bin/env python3
"""Extract the elementary stream from an ac3spdif 48 kHz HDMI --dump file."""
import argparse
import array
import struct
import sys


def packets(source):
    """Undo IEC 61937 little-endian word packing and DD+, MAT or Type IV framing."""
    sizes = {0x15: 24576, 0x16: 61440, 0x0211: 8192, 0x0411: 32768}
    previous = None
    while header := source.read(8):
        if len(header) != 8:
            raise ValueError("partial IEC 61937 preamble")
        pa, pb, kind, length = struct.unpack("<4H", header)
        if (pa, pb) != (0xf872, 0x4e1f) or kind not in sizes:
            raise ValueError("expected a DD+, TrueHD or DTS-HD MA burst")
        if previous is not None and kind != previous:
            raise ValueError("stream type changed")
        previous = kind
        data = source.read(sizes[kind] - 8)
        if len(data) != sizes[kind] - 8 or not 0 < length <= len(data):
            raise ValueError("partial burst or invalid payload size")
        words = array.array("H", data)
        words.byteswap()
        payload = words.tobytes()[:length]
        if kind == 0x15:
            if not payload.startswith(b"\x0b\x77"):
                raise ValueError("missing E-AC-3 sync")
            yield payload
        elif kind in (0x0211, 0x0411):
            if not payload.startswith(bytes.fromhex("0100000000000000fefe")):
                raise ValueError("missing DTS-HD wrapper")
            size = int.from_bytes(payload[10:12], "big")
            frame = payload[12:12 + size]
            if len(frame) != size or not frame.startswith(bytes.fromhex("7ffe8001")):
                raise ValueError("invalid DTS core")
            core = ((int.from_bytes(frame[5:8], "big") >> 4) & 0x3fff) + 1
            if not frame[core:].startswith(bytes.fromhex("64582025")):
                raise ValueError("missing DTS-HD extension")
            yield frame
        else:
            # The app's 48 kHz TrueHD encoder produces 24 short access units
            # per MAT packet. The first follows the 20-byte MAT start code.
            if length != 61424 or payload[:2] != b"\x07\x9e":
                raise ValueError("invalid TrueHD MAT packet")
            for i in range(24):
                start = i * 2560 if i else 20
                end = min((i + 1) * 2560, 61408)
                if i == 11:
                    end = 30708  # MAT middle code
                size = (int.from_bytes(payload[start:start + 2], "big") & 0xfff) * 2
                if size < 4 or start + size > end:
                    raise ValueError("unexpected TrueHD access unit size")
                yield payload[start:start + size]
    if previous is None:
        raise ValueError("empty dump")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=argparse.FileType("rb"))
    args = parser.parse_args()
    try:
        for packet in packets(args.dump):
            sys.stdout.buffer.write(packet)
    except ValueError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
