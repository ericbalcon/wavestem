#!/usr/bin/env python3
"""Writes two short test files (no external modules):
  song.wav   12 s, 44.1 kHz stereo: kick + hi-hat + bass + a sung-like vowel
  voice.wav   6 s, 48 kHz mono: vowel with pitch glide + noise
"""
import math, random, struct, sys, wave

def write(path, sr, chans):
    with wave.open(path, 'wb') as w:
        w.setnchannels(len(chans)); w.setsampwidth(2); w.setframerate(sr)
        n = len(chans[0]); data = bytearray()
        for i in range(n):
            for c in chans:
                data += struct.pack('<h', max(-32767, min(32767, int(c[i] * 32767))))
        w.writeframes(bytes(data))

def vowel(t, f0):
    # harmonics shaped by two formants (about "ah")
    s = 0.0
    for h in range(1, 25):
        f = h * f0
        a = math.exp(-((f - 750) / 180) ** 2) + 0.6 * math.exp(-((f - 1200) / 220) ** 2) + 0.2 / h
        s += a * math.sin(2 * math.pi * f * t)
    return s * 0.08

random.seed(1)
out = sys.argv[1] if len(sys.argv) > 1 else '.'
sr = 44100; n = sr * 12
L = [0.0] * n; R = [0.0] * n
for i in range(n):
    t = i / sr; beat = t % 0.5
    kick = math.exp(-beat * 30) * math.sin(2 * math.pi * (50 + 80 * math.exp(-beat * 40)) * beat) * 0.6
    hat = (random.random() * 2 - 1) * math.exp(-((t + 0.25) % 0.5) * 80) * 0.15
    bass = math.sin(2 * math.pi * (55 if int(t) % 2 == 0 else 73.4) * t) * 0.25
    voc = vowel(t, 220 * 2 ** (math.floor(t / 1.5) % 3 / 12)) if 2 < t < 10 and (t % 3) < 2.2 else 0.0
    L[i] = kick + hat * 0.8 + bass + voc
    R[i] = kick + hat * 1.2 + bass + voc
write(out + '/song.wav', sr, [L, R])

sr = 48000; n = sr * 6
M = [0.0] * n
for i in range(n):
    t = i / sr
    M[i] = (vowel(t, 160 + 40 * math.sin(t * 2)) if (t % 2) < 1.4 else 0.0) + (random.random() * 2 - 1) * 0.05
write(out + '/voice.wav', sr, [M])
print('wrote', out + '/song.wav', out + '/voice.wav')
