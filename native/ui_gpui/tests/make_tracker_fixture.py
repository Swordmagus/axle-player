"""Generate one original 7.68-second, four-channel ProTracker module."""
from pathlib import Path
from argparse import ArgumentParser
import hashlib
import struct

args = ArgumentParser(description=__doc__)
args.add_argument("output", type=Path, help="Path for the generated .mod in a test artifact directory")
destination = args.parse_args().output
title = b"Player tracker check".ljust(20, b"\0")
wave = bytes(((i if i < 32 else 63 - i) * 3 - 46) % 256 for i in range(64))
sample = b"Triangle".ljust(22, b"\0") + struct.pack(">HBBHH", 32, 0, 24, 0, 32)
empty = bytes(28) + b"\0\x01"
order = bytes([1, 127]) + bytes(128)
pattern = bytearray(64 * 4 * 4)

def event(row, channel, sample=0, period=0, effect=0, value=0):
    offset = (row * 4 + channel) * 4
    pattern[offset:offset+4] = bytes([(sample & 0xf0) | (period >> 8), period & 255,
                                      (sample << 4) | effect, value])


event(0, 1, effect=15, value=6)
event(0, 2, effect=15, value=125)
for row, period in zip(range(0, 64, 8), [428, 339, 285, 320, 381, 320, 285, 428]):
    event(row, 0, 1, period)
module = title + sample + empty * 30 + order + b"M.K." + pattern + wave
assert len(module) == 2172 and module[1080:1084] == b"M.K."
destination.parent.mkdir(parents=True, exist_ok=True)
destination.write_bytes(module)
print(destination.name, len(module), hashlib.sha256(module).hexdigest())
