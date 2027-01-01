#!/usr/bin/env python3
"""Makes hits.pack: three drum sounds, generated here (no recordings).

    python3 make-pack.py

The format is this example's own, little-endian: "HITS", the number of sounds,
then each one's first sample and length (32-bit), then 16-bit mono at 48 kHz.
"""
import math
import os
import random
import struct

SR = 48000
rng = random.Random(1)


def sound(seconds, f):
    return [f(i / SR) for i in range(int(seconds * SR))]


def fade(t, seconds):
    return min(1, (seconds - t) / 0.01)


kick = sound(0.4, lambda t: fade(t, 0.4) * math.exp(-t * 11) * math.sin(2 * math.pi * (48 * t + 3.2 * (1 - math.exp(-t * 38)))))
snare = sound(0.25, lambda t: fade(t, 0.25) * (0.5 * math.exp(-t * 24) * math.sin(2 * math.pi * 190 * t) + 0.5 * math.exp(-t * 19) * rng.uniform(-1, 1)))
last = [0.0]


def hiss(t):
    x = rng.uniform(-1, 1)
    y, last[0] = x - last[0], x   # brighter: the difference of neighbours
    return 0.5 * y


hat = sound(0.35, lambda t: fade(t, 0.35) * math.exp(-t * 14) * hiss(t))

sounds = [kick, snare, hat]
head = struct.pack("<4sI", b"HITS", len(sounds))
at = 0
for s in sounds:
    head += struct.pack("<II", at, len(s))
    at += len(s)
body = b"".join(struct.pack("<%dh" % len(s), *[round(max(-1, min(1, x)) * 32000) for x in s]) for s in sounds)
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "hits.pack"), "wb") as f:
    f.write(head + body)
print("hits.pack: %d bytes" % len(head + body))
