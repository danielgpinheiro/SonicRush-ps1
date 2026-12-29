"""Pre-emphasis and limiter for sounds stored on the SPU (srb.py; from the Sonic R port's converter, its plan D40).

The SPU interpolates every voice with psx-spx's 4-point table (a cosine window, "4-Point Gaussian Interpolation"), a
low-pass that depends only on f / stored rate: -1.7 dB at 0.18, -3.9 at 0.27, -7.0 at 0.36, -11.2 at 0.45. Each sound is
filtered at its source rate, before psxavenc, by a symmetric FIR fitted to the inverse of that response up to EMPH_TOP of
the stored band, at most EMPH_CAP dB. Deterministic (integer output, fixed design). spu_gauss.txt is the hardware's table.
"""
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
EMPH_TAPS = 15
EMPH_CAP = 9.0      # dB
EMPH_TOP = 0.45     # of the stored rate: the boost is fitted up to here, flat (no boost) past the stored band
EMPH_LIMIT_MS = 3   # the limiter's window: a peak's gain is held and faded over this much on each side
_gauss, _taps = None, {}


def gauss_table():
    """psx-spx's interpolation table"""
    global _gauss
    if _gauss is None:
        with open(os.path.join(HERE, "spu_gauss.txt")) as f:
            _gauss = [int(w) for line in f if not line.startswith("#") for w in line.split()]
        assert len(_gauss) == 512
    return _gauss


def spu_gain(x, stored):
    """the SPU voice's amplitude gain for a sine at x = f / stored rate, played at 44.1 kHz (pitch = stored / 44100
    * 0x1000): the table's weights at every phase the pitch counter visits, averaged as the hardware outputs them"""
    import cmath
    import math
    g = gauss_table()
    pitch = stored * 4096 // 44100
    phases = sorted({(k * pitch >> 4) & 0xFF for k in range(4096)})
    acc = 0
    w = 2 * math.pi * x
    for i in phases:
        h = (g[0x0FF - i] * cmath.exp(-3j * w) + g[0x1FF - i] * cmath.exp(-2j * w) + g[0x100 + i] * cmath.exp(-1j * w)
             + g[i]) / 32768
        acc += h * cmath.exp(1j * w * (2 - i / 256))  # against the ideal sample at the same instant
    return abs(acc / len(phases))


def emph_taps(src, stored):
    """the FIR (EMPH_TAPS, symmetric) at the source rate for a sample stored at `stored`: least squares on a grid"""
    import math
    key = (src, stored)
    if key in _taps:
        return _taps[key]
    r = src / stored
    half = EMPH_TAPS // 2
    rows, rhs, wts = [], [], []
    for k in range(400):
        y = 0.5 * k / 399                    # f / source rate
        x = y * r                            # f / stored rate
        if x <= EMPH_TOP:
            t, wt = min(10 ** (EMPH_CAP / 20), 1 / spu_gain(x, stored)), 1.0
        elif x < 0.5:
            continue                         # the transition up to the stored Nyquist: free
        else:
            t, wt = 1.0, 0.3                 # past the stored band (cut by the resampler): no boost
        rows.append([1.0] + [2 * math.cos(2 * math.pi * y * n) for n in range(1, half + 1)])
        rhs.append(t)
        wts.append(wt)
    n = half + 1
    a = [[sum(wts[i] * rows[i][p] * rows[i][q] for i in range(len(rows))) for q in range(n)] for p in range(n)]
    b = [sum(wts[i] * rows[i][p] * rhs[i] for i in range(len(rows))) for p in range(n)]
    for c in range(n):                       # Gaussian elimination, partial pivoting
        m = max(range(c, n), key=lambda i: abs(a[i][c]))
        a[c], a[m], b[c], b[m] = a[m], a[c], b[m], b[c]
        for i in range(c + 1, n):
            f = a[i][c] / a[c][c]
            for j in range(c, n):
                a[i][j] -= f * a[c][j]
            b[i] -= f * b[c]
    coef = [0.0] * n
    for i in reversed(range(n)):
        coef[i] = (b[i] - sum(a[i][j] * coef[j] for j in range(i + 1, n))) / a[i][i]
    taps = [coef[abs(k)] for k in range(-half, half + 1)]
    _taps[key] = taps
    return taps


def wav_pcm(path):
    """-> (rate, 16-bit mono samples) of a PCM WAV (16-bit, or 8-bit unsigned)"""
    b = open(path, "rb").read()
    i, rate, bits, data = 12, 0, 16, b""
    while i + 8 <= len(b):
        cid, n = b[i:i + 4], struct.unpack("<I", b[i + 4:i + 8])[0]
        if cid == b"fmt ":
            rate, bits = struct.unpack("<I", b[i + 12:i + 16])[0], struct.unpack("<H", b[i + 22:i + 24])[0]
        elif cid == b"data":
            data = b[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    if bits == 8:
        return rate, [(v - 128) << 8 for v in data]
    return rate, list(struct.unpack(f"<{len(data) // 2}h", data[:len(data) // 2 * 2]))


def limit(x, rate):
    """a peak the boost pushed past 16 bits is turned down, not clipped: the gain each sample needs, its minimum
    over a window either side, then averaged over the same window (never above the gain any peak in reach needs)"""
    need = [min(1.0, 32767 / abs(v)) if v else 1.0 for v in x]
    if min(need) >= 1.0:
        return [int(v) for v in x], 0, 0.0
    w = max(1, rate * EMPH_LIMIT_MS // 1000 // 2)
    n = len(x)
    lo = [min(need[max(0, i - w):i + w + 1]) for i in range(n)]
    pre = [0.0]
    for v in lo:
        pre.append(pre[-1] + v)
    g = [(pre[min(n, i + w + 1)] - pre[max(0, i - w)]) / (min(n, i + w + 1) - max(0, i - w)) for i in range(n)]
    out = [max(-32768, min(32767, int(round(v * gi)))) for v, gi in zip(x, g)]
    import math
    return out, sum(1 for gi in g if gi < 1.0), 20 * math.log10(min(g))
