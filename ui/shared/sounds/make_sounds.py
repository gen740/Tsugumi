"""Synthesizes short notification sounds inspired by the dusky thrush (ツグミ).

Each sound is a 44.1 kHz mono 16-bit WAV, under 1.5 s, built from FM chirps,
soft bell partials and short trills so they read as "a small bird" without
copying any recording.
"""

import sys
import wave
from pathlib import Path

import numpy as np

RATE = 44100


def env(n, attack=0.004, release=0.08):
    t = np.arange(n) / RATE
    a = np.clip(t / attack, 0, 1)
    r = np.clip((n / RATE - t) / release, 0, 1)
    return a * r


def chirp(dur, f0, f1, curve=1.0, amp=1.0, harm=0.18):
    n = int(dur * RATE)
    x = np.linspace(0, 1, n) ** curve
    f = f0 + (f1 - f0) * x
    ph = 2 * np.pi * np.cumsum(f) / RATE
    s = np.sin(ph) + harm * np.sin(2 * ph) + 0.05 * np.sin(3 * ph)
    return amp * s * env(n, 0.003, dur * 0.45)


def bell(dur, f, amp=1.0, decay=3.5):
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    partials = [(1.0, 1.0), (2.0, 0.35), (2.76, 0.18), (5.4, 0.06)]
    s = sum(a * np.sin(2 * np.pi * f * k * t) * np.exp(-decay * k ** 0.5 * t) for k, a in partials)
    return amp * s * env(n, 0.002, 0.05)


def trill(dur, f, rate_hz, amp=1.0, wobble=180):
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    ff = f + wobble * np.sin(2 * np.pi * rate_hz * t)
    ph = 2 * np.pi * np.cumsum(ff) / RATE
    gate = 0.5 * (1 + np.sin(2 * np.pi * rate_hz * t - np.pi / 2)) ** 1.5
    return amp * np.sin(ph) * gate * env(n, 0.01, 0.12)


def place(track, sig, at):
    i = int(at * RATE)
    end = min(len(track), i + len(sig))
    track[i:end] += sig[: end - i]


def reverb(x, mix=0.18):
    out = x.copy()
    for delay, g in [(0.031, 0.5), (0.047, 0.35), (0.071, 0.25), (0.113, 0.15)]:
        d = int(delay * RATE)
        out[d:] += g * mix * x[:-d]
    return out


def finish(x):
    x = reverb(x)
    x = x / (np.max(np.abs(x)) + 1e-9) * 0.45
    return x


def soft(dur, f0, f1, amp=1.0, attack=0.03, vib=0.0):
    """A round, breathy whistle: sine only, slow attack, long tail."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    x = np.linspace(0, 1, n)
    f = f0 + (f1 - f0) * (0.5 - 0.5 * np.cos(np.pi * x)) + vib * np.sin(2 * np.pi * 5.5 * t)
    ph = 2 * np.pi * np.cumsum(f) / RATE
    s = np.sin(ph) + 0.06 * np.sin(2 * ph)
    return amp * s * env(n, attack, dur * 0.6)


def wood(dur, f, amp=1.0, decay=5.0):
    """A soft marimba-like note: low partials, fast decay of the overtones."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    s = (np.sin(2 * np.pi * f * t) * np.exp(-decay * t)
         + 0.25 * np.sin(2 * np.pi * f * 4.0 * t) * np.exp(-decay * 4 * t)
         + 0.10 * np.sin(2 * np.pi * f * 2.0 * t) * np.exp(-decay * 2 * t))
    return amp * s * env(n, 0.006, 0.08)


def epiano(dur, f, amp=1.0, decay=2.4, index=1.4):
    """A soft electric-piano / glass tone: FM with a 1:1 ratio whose brightness fades fast."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    mod = index * np.exp(-7.0 * t) * np.sin(2 * np.pi * f * t)
    s = np.sin(2 * np.pi * f * t + mod) * np.exp(-decay * t)
    s += 0.12 * np.sin(2 * np.pi * f * 3.0 * t) * np.exp(-decay * 3 * t)
    return amp * s * env(n, 0.004, 0.1)


def drop(dur, f0, f1, amp=1.0, sweep=0.07, decay=18.0):
    """A round water-drop 'pop': a sine that bends up quickly and dies away."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    f = f1 + (f0 - f1) * np.exp(-t / (sweep / 3))
    ph = 2 * np.pi * np.cumsum(f) / RATE
    return amp * np.sin(ph) * np.exp(-decay * t) * env(n, 0.003, 0.03)


def pad(dur, freqs, amp=1.0, attack=0.28, release=0.9):
    """A soft swell: a few detuned sines per note, slow in and slow out."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    s = np.zeros(n)
    for f in freqs:
        for d in (-1.2, 0.0, 1.3):
            s += np.sin(2 * np.pi * (f + d) * t + d) + 0.08 * np.sin(4 * np.pi * (f + d) * t)
    s /= len(freqs) * 3
    a = 0.5 - 0.5 * np.cos(np.pi * np.clip(t / attack, 0, 1))
    r = np.clip((dur - t) / release, 0, 1) ** 2
    return amp * s * a * r


def hum(dur, f, amp=1.0, attack=0.07, decay=2.2):
    """A warm, steady tone (sine + a little 2nd/3rd harmonic) with a soft start and a natural fade."""
    n = int(dur * RATE)
    t = np.arange(n) / RATE
    s = np.sin(2 * np.pi * f * t) + 0.15 * np.sin(4 * np.pi * f * t) + 0.04 * np.sin(6 * np.pi * f * t)
    a = 0.5 - 0.5 * np.cos(np.pi * np.clip(t / attack, 0, 1))
    return amp * s * a * np.exp(-decay * t) * env(n, 0.001, 0.25)


def knock(f, amp=1.0):
    """A muted knock on wood: low body, very short."""
    n = int(0.3 * RATE)
    t = np.arange(n) / RATE
    body = np.sin(2 * np.pi * f * t) * np.exp(-22 * t)
    body += 0.5 * np.sin(2 * np.pi * f * 2.3 * t) * np.exp(-40 * t)
    rng = np.random.default_rng(7)
    tap = rng.standard_normal(n) * np.exp(-400 * t)
    tap = np.convolve(tap, np.ones(12) / 12, mode="same")  # crude low-pass
    return amp * (body + 0.35 * tap) * env(n, 0.001, 0.05)


def sounds():
    out = {}

    # できた: two warm wooden notes, a fifth apart (A4 -> E5). Kept from v2.
    x = np.zeros(int(1.4 * RATE))
    place(x, wood(1.0, 440.0, 1.0, 4.0), 0.0)
    place(x, wood(1.1, 659.3, 0.9, 3.6), 0.22)
    out["01-dekita"] = finish(x)

    # きらり: a glassy electric-piano dyad (C5 + E5, rolled), bright but not sharp.
    x = np.zeros(int(1.5 * RATE))
    place(x, epiano(1.4, 523.3, 1.0), 0.0)
    place(x, epiano(1.4, 659.3, 0.8), 0.05)
    out["02-kirari"] = finish(x)

    # ぽこん: two round water drops, the second a little higher. Short and playful.
    x = np.zeros(int(0.6 * RATE))
    place(x, drop(0.3, 380, 620), 0.0)
    place(x, drop(0.3, 460, 780, 0.85), 0.13)
    out["03-pokon"] = finish(x)

    # ふわり: a soft F major chord (F4 A4 C5), rolled gently upward, that fades out.
    # v3 used detuned sines on Fmaj7 and sounded wobbly; this one is clean and settles.
    x = np.zeros(int(1.5 * RATE))
    for i, f in enumerate([349.2, 440.0, 523.3]):
        place(x, hum(1.4 - i * 0.07, f, 1.0 - i * 0.12), i * 0.07)
    out["04-fuwari"] = finish(x) * (0.38 / 0.45)

    # とんとん: two muted knocks on wood, like a gentle tap on the door.
    x = np.zeros(int(0.6 * RATE))
    place(x, knock(330), 0.0)
    place(x, knock(330, 0.8), 0.17)
    out["05-tonton"] = finish(x)
    return out


def main(dest):
    dest.mkdir(parents=True, exist_ok=True)
    for name, x in sounds().items():
        data = (x * 32767).astype("<i2").tobytes()
        # "01-dekita" is written as dekita.wav, the preset name.
        with wave.open(str(dest / f"{name.split('-', 1)[1]}.wav"), "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(RATE)
            w.writeframes(data)
        print(name, f"{len(x) / RATE:.2f}s")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
