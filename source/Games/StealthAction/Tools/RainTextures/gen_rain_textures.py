"""
Rain texture generator for StealthAction (Rain/RAIN_DESIGN.md, section 13).

Run with Blender's bundled Python (it has numpy; the system Python has none):
    D:/SteamLibrary/steamapps/common/Blender/5.1/python/bin/python.exe -I gen_rain_textures.py [out_dir] [style ...]

Writes straight-alpha RGBA PNGs (rgb = brightness, alpha = coverage) into GameData/textures/particles/rain/:
    <style>/rain_streaks.png, rain_cards_mid.png, rain_curtains_far.png, rain_splashes.png, rain_patches.png
    rain_mist.png (shared by all styles)
plus contact_sheet_<style>.png next to this script (an index of the atlases; the look is judged in game).

Styles are distinctly different but all aim at real rain (the profile's "look" picks one at runtime):
    heavy  big drops on wet hard ground: tall see-through crowns that tear into fingers and throw droplets
    fine   small drops: low faint crowns, a soft haze of tiny droplets, thin soft streaks, misty far rain
    spray  prompt splashes: no crown wall, a wide low fan of droplets skimming the ground, film-like streaks

Everything is drawn as physics, not as shapes: droplets are mostly sub-pixel and fly ballistically, every frame is
the average of several moments inside the exposure (real motion blur), sheets are translucent with flow streaks and
tear open, rims break into beads. Deterministic: every random value comes from a fixed seed.

Image row 0 is the top of a tile, which is the top of the particle quad (v = 0 at the top).
"""

import math
import os
import struct
import sys
import zlib

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, '..', '..', 'GameData', 'textures', 'particles', 'rain'))
TAU = 2.0 * math.pi


# =====================================================================================================================
# Basics: PNG writing, smoothstep, a straight-alpha layer with "over" compositing, primitives, noise
# =====================================================================================================================

def write_png(path, rgba):
    """rgba: float array (h, w, 4) in 0..1, row 0 = top."""
    h, w, _ = rgba.shape
    data = (np.clip(rgba, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8).reshape(h, w * 4)
    raw = np.concatenate([np.zeros((h, 1), np.uint8), data], axis=1).tobytes()

    def chunk(tag, payload):
        body = tag + payload
        return struct.pack('>I', len(payload)) + body + struct.pack('>I', zlib.crc32(body) & 0xFFFFFFFF)

    png = (b'\x89PNG\r\n\x1a\n'
           + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
           + chunk(b'IDAT', zlib.compress(raw, 9))
           + chunk(b'IEND', b''))
    with open(path, 'wb') as f:
        f.write(png)


def smoothstep(e0, e1, x):
    t = np.clip((np.asarray(x, dtype=np.float64) - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def sstep(e0, e1, x):
    return float(smoothstep(e0, e1, x))


class Layer:
    """Straight-alpha image built by compositing elements "over" each other. p = brightness * alpha."""

    def __init__(self, w, h):
        self.w, self.h = w, h
        self.a = np.zeros((h, w), np.float64)
        self.p = np.zeros((h, w), np.float64)

    def over(self, cov, lum, y0=0, x0=0):
        hh, ww = cov.shape
        cov = np.clip(cov, 0.0, 1.0)
        a = self.a[y0:y0 + hh, x0:x0 + ww]
        p = self.p[y0:y0 + hh, x0:x0 + ww]
        p *= 1.0 - cov
        p += cov * lum
        a *= 1.0 - cov
        a += cov

    def over_idx(self, cov, lum, rows, cols):
        ix = np.ix_(rows, cols)
        cov = np.clip(cov, 0.0, 1.0)
        self.p[ix] = self.p[ix] * (1.0 - cov) + cov * lum
        self.a[ix] = self.a[ix] * (1.0 - cov) + cov

    def mask(self, m):
        self.a *= m
        self.p *= m

    def downsampled(self, s):
        if s == 1:
            return self
        h, w = self.h // s, self.w // s
        out = Layer(w, h)
        out.a = self.a.reshape(h, s, w, s).mean(axis=(1, 3))
        out.p = self.p.reshape(h, s, w, s).mean(axis=(1, 3))
        return out

    def rgba(self, empty_lum=1.0):
        lum = np.where(self.a > 1e-6, self.p / np.maximum(self.a, 1e-6), empty_lum)
        lum = np.clip(lum, 0.0, 1.0)
        return np.dstack([lum, lum, lum, np.clip(self.a, 0.0, 1.0)])


def region(L, x0, y0, x1, y1):
    xa = max(0, int(math.floor(x0)))
    xb = min(L.w, int(math.ceil(x1)) + 1)
    ya = max(0, int(math.floor(y0)))
    yb = min(L.h, int(math.ceil(y1)) + 1)
    if xa >= xb or ya >= yb:
        return None
    ys, xs = np.mgrid[ya:yb, xa:xb].astype(np.float64)
    return ya, xa, xs + 0.5, ys + 0.5


def capsule(L, x0, y0, x1, y1, r, alpha, lum, soft=1.0):
    """Line segment with round caps, radius r (pixels), antialiased over `soft` pixels."""
    if alpha <= 1e-4 or r <= 0.0:
        return
    pad = r + 2.0 * soft
    g = region(L, min(x0, x1) - pad, min(y0, y1) - pad, max(x0, x1) + pad, max(y0, y1) + pad)
    if g is None:
        return
    ya, xa, xs, ys = g
    dx, dy = x1 - x0, y1 - y0
    l2 = dx * dx + dy * dy
    t = np.clip(((xs - x0) * dx + (ys - y0) * dy) / l2, 0.0, 1.0) if l2 > 1e-9 else 0.0
    d = np.hypot(xs - (x0 + t * dx), ys - (y0 + t * dy))
    L.over(np.clip((r - d) / soft + 0.5, 0.0, 1.0) * alpha, lum, ya, xa)


def blob(L, x, y, rx, ry, alpha, lum):
    if alpha <= 1e-4:
        return
    g = region(L, x - 3.0 * rx, y - 3.0 * ry, x + 3.0 * rx, y + 3.0 * ry)
    if g is None:
        return
    ya, xa, xs, ys = g
    cov = alpha * np.exp(-0.5 * (((xs - x) / rx) ** 2 + ((ys - y) / ry) ** 2))
    L.over(cov, lum, ya, xa)


def ring(L, x, y, r, squash, width, alpha, lum, rmod=None, amod=None):
    """A circle of radius r on a plane seen at an angle (squash = vertical scale), Gaussian profile `width` wide."""
    if alpha <= 1e-4 or r <= 0.0:
        return
    pad = 4.0 * width + 0.3 * r + 2.0
    g = region(L, x - r - pad, y - (r + pad) * squash - 2.0, x + r + pad, y + (r + pad) * squash + 2.0)
    if g is None:
        return
    ya, xa, xs, ys = g
    dx = xs - x
    dy = (ys - y) / squash
    dist = np.hypot(dx, dy)
    ang = np.arctan2(dy, dx)
    rr = r * (1.0 + rmod(ang)) if rmod is not None else r
    cov = alpha * np.exp(-0.5 * ((dist - rr) / width) ** 2)
    if amod is not None:
        cov = cov * amod(ang)
    L.over(cov, lum, ya, xa)


def harmonics(rng, amp, kmin=2, kmax=7):
    """Smooth random function of an angle, roughly in [-amp, amp]."""
    ks = np.arange(kmin, kmax + 1)
    ph = rng.uniform(0.0, TAU, len(ks))
    w = rng.uniform(0.4, 1.0, len(ks)) / np.sqrt(ks)
    w = w / w.sum()

    def f(ang):
        ang = np.asarray(ang, dtype=np.float64)
        out = np.zeros_like(ang)
        for k, p, wk in zip(ks, ph, w):
            out += wk * np.sin(k * ang + p)
        return amp * out

    return f


def wrap_angle(a):
    return (a + math.pi) % TAU - math.pi


def power_size(rng, lo, hi, p=2.5):
    """Mostly small, a few large: like real secondary droplets."""
    return lo + (hi - lo) * rng.random() ** p


def noise_at(lat, x, y):
    """Value noise on a periodic lattice."""
    cy, cx = lat.shape
    xf = np.floor(x)
    yf = np.floor(y)
    fx = x - xf
    fy = y - yf
    sx = fx * fx * (3.0 - 2.0 * fx)
    sy = fy * fy * (3.0 - 2.0 * fy)
    x0 = xf.astype(np.int64) % cx
    y0 = yf.astype(np.int64) % cy
    x1 = (x0 + 1) % cx
    y1 = (y0 + 1) % cy
    a = lat[y0, x0]
    b = lat[y0, x1]
    c = lat[y1, x0]
    d = lat[y1, x1]
    return (a * (1.0 - sx) + b * sx) * (1.0 - sy) + (c * (1.0 - sx) + d * sx) * sy


def fbm(rng, u, v, cells_x, cells_y, octaves=5, gain=0.5):
    """u, v in [0, 1): periodic over the unit square. Returns roughly 0..1, mean 0.5."""
    total = np.zeros_like(u)
    norm = 0.0
    amp = 1.0
    for o in range(octaves):
        cxo, cyo = cells_x * 2 ** o, cells_y * 2 ** o
        lat = rng.random((cyo, cxo))
        total += amp * noise_at(lat, u * cxo, v * cyo)
        norm += amp
        amp *= gain
    return total / norm


def stretch(f, contrast):
    return np.clip((f - 0.5) * contrast + 0.5, 0.0, 1.0)


def gaussian_blur_1d(img, sigma, axis, wrap):
    if sigma <= 0.0:
        return img
    rad = int(math.ceil(3.0 * sigma))
    k = np.exp(-0.5 * (np.arange(-rad, rad + 1) / sigma) ** 2)
    k /= k.sum()
    out = np.zeros_like(img)
    for i, w in enumerate(k):
        shift = i - rad
        shifted = np.roll(img, shift, axis=axis)
        if not wrap:
            sl = [slice(None)] * img.ndim
            if shift > 0:
                sl[axis] = slice(0, shift)
                shifted[tuple(sl)] = 0.0
            elif shift < 0:
                sl[axis] = slice(img.shape[axis] + shift, None)
                shifted[tuple(sl)] = 0.0
        out += w * shifted
    return out


def blur2(img, sigma):
    return gaussian_blur_1d(gaussian_blur_1d(img, sigma, 0, False), sigma, 1, False)


# =====================================================================================================================
# Styles. Lengths in the splash part are in units of the cell (a cell is roughly 12 cm, a splash lives ~0.2 s).
# =====================================================================================================================

STYLES = {
    'heavy': dict(
        label='Heavy: big drops on wet ground, tall crowns that throw droplets, long crisp streaks',
        streaks=dict(rd=(8.0, 10.0), blur=3.2, tails=(0.28, 0.35, 0.22, 0.40, 0.15), modes=0.06, glint=0.22, peak=1.0),
        cards=dict(counts=(20, 24, 28, 32), faint=(8, 10, 12, 14), length=(90, 230), sigma=(0.85, 1.5),
                   alpha=(0.35, 0.95), wobble=0.03),
        curtains=dict(counts=(900, 1100, 1300, 1500), length=(50, 140), sigma=(0.45, 0.7), alpha=(0.12, 0.40),
                      veil=0.8, blur_v=2.2),
        crowns=[
            dict(R=0.19, H=0.24, flare=0.30, lean=0.00, fingers=15, finger_len=0.050, tilt=0.45, drop_r=0.0050,
                 n_spray=26, spray_vu=(0.25, 0.85), n_eject=18, seed=11),
            dict(R=0.22, H=0.17, flare=0.45, lean=0.18, fingers=11, finger_len=0.060, tilt=0.65, drop_r=0.0060,
                 n_spray=20, spray_vu=(0.25, 0.8), n_eject=14, seed=23),
            dict(R=0.14, H=0.21, flare=0.20, lean=-0.05, fingers=18, finger_len=0.038, tilt=0.35, drop_r=0.0040,
                 n_spray=34, spray_vu=(0.25, 0.85), n_eject=24, seed=37),
        ],
        puff=dict(n=34, vr=(0.08, 0.38), vu=(0.25, 0.75), r=(0.0018, 0.0048), haze=0.13, seed=81),
        splats=[
            dict(R=0.26, irregular=0.06, fingers=16, finger_len=0.035, n_spray=22, drop_r=0.005, seed=91),
            dict(R=0.21, irregular=0.13, fingers=10, finger_len=0.045, n_spray=14, drop_r=0.006, seed=92),
        ],
        ripples=dict(width=1.0, alpha=1.0),
        jet=dict(H=0.30, rb=0.013, drop=0.011, crown=True, seed=72),
        drip_jets=0.5,
    ),
    'fine': dict(
        label='Fine: small drops, low faint crowns and a haze of tiny droplets, thin soft streaks, misty distance',
        streaks=dict(rd=(6.0, 7.5), blur=4.0, tails=(0.45, 0.55, 0.40, 0.60, 0.35), modes=0.03, glint=0.0, peak=0.85),
        cards=dict(counts=(36, 44, 52, 60), faint=(20, 24, 28, 32), length=(40, 110), sigma=(0.6, 1.0),
                   alpha=(0.2, 0.6), wobble=0.02),
        curtains=dict(counts=(1400, 1700, 2000, 2300), length=(30, 90), sigma=(0.4, 0.6), alpha=(0.08, 0.30),
                      veil=1.25, blur_v=2.8),
        crowns=[
            dict(R=0.09, H=0.032, flare=0.35, fingers=0, sheet=0.45, rim=0.5, rim_break=0.35, drop_r=0.0030, haze=0.20,
                 n_spray=40, spray_vr=(0.05, 0.30), spray_vu=(0.15, 0.60), spray_r=(0.0010, 0.0026),
                 n_eject=10, eject_vr=(0.3, 0.8), eject_vu=(0.03, 0.20), eject_r=(0.0008, 0.0018), flash=0.7, seed=111),
            dict(R=0.11, H=0.025, flare=0.50, lean=0.10, fingers=8, finger_len=0.010, tilt=0.7, sheet=0.4, rim=0.55, rim_break=0.3,
                 drop_r=0.0028, haze=0.12, n_spray=30, spray_vr=(0.05, 0.35), spray_vu=(0.12, 0.50),
                 spray_r=(0.0010, 0.0024), n_eject=12, eject_vr=(0.3, 0.9), eject_vu=(0.03, 0.18),
                 eject_r=(0.0008, 0.0018), flash=0.7, seed=123),
            dict(R=0.07, H=0.045, flare=0.30, fingers=0, sheet=0.5, rim=0.5, rim_break=0.35, drop_r=0.0030, haze=0.24,
                 n_spray=50, spray_vr=(0.04, 0.22), spray_vu=(0.25, 0.80), spray_r=(0.0010, 0.0026),
                 n_eject=8, eject_vr=(0.3, 0.7), eject_vu=(0.05, 0.25), eject_r=(0.0008, 0.0018), flash=0.6, seed=137),
        ],
        puff=dict(n=18, vr=(0.05, 0.25), vu=(0.15, 0.50), r=(0.0010, 0.0028), haze=0.18, seed=181),
        splats=[
            dict(R=0.14, irregular=0.05, fingers=0, finger_len=0.0, n_spray=16, drop_r=0.003, sheet=0.8,
                 spray_r=(0.0010, 0.0024), seed=191),
            dict(R=0.11, irregular=0.10, fingers=6, finger_len=0.02, n_spray=10, drop_r=0.003,
                 spray_r=(0.0010, 0.0024), seed=192),
        ],
        ripples=dict(width=0.75, alpha=0.75),
        jet=dict(H=0.12, rb=0.008, drop=0.006, crown=False, seed=172),
        drip_jets=0.2,
    ),
    'spray': dict(
        label='Spray: prompt splashes with no crown wall, a wide low fan of droplets, uniform film-like streaks',
        streaks=dict(rd=(8.0, 10.0), blur=2.6, tails=(0.12, 0.18, 0.08, 0.20, 0.10), modes=0.10, glint=0.30, peak=1.0),
        cards=dict(counts=(24, 28, 32, 36), faint=(10, 12, 14, 16), length=(70, 180), sigma=(0.75, 1.3),
                   alpha=(0.3, 0.85), wobble=0.07),
        curtains=dict(counts=(1000, 1200, 1400, 1600), length=(40, 120), sigma=(0.45, 0.7), alpha=(0.10, 0.35),
                      veil=0.95, blur_v=2.4),
        crowns=[
            dict(R=0.16, H=0.035, flare=0.8, fingers=0, sheet=0.22, rim=0.3, rim_break=0.65, drop_r=0.004, haze=0.05,
                 n_spray=20, spray_vu=(0.10, 0.40), n_eject=80, eject_vr=(0.5, 1.5), eject_vu=(0.08, 0.45),
                 eject_r=(0.0018, 0.0045), eject_t=(0.0, 0.12), seed=211),
            dict(R=0.18, H=0.030, flare=0.9, lean=0.25, fingers=0, sheet=0.2, rim=0.3, rim_break=0.65, drop_r=0.004, haze=0.05,
                 n_spray=16, spray_vu=(0.10, 0.35), n_eject=70, eject_vr=(0.5, 1.4), eject_vu=(0.06, 0.40),
                 eject_r=(0.0018, 0.0045), eject_t=(0.0, 0.12), seed=223),
            dict(R=0.12, H=0.050, flare=0.6, fingers=0, sheet=0.25, rim=0.35, rim_break=0.6, drop_r=0.0035, haze=0.06,
                 n_spray=24, spray_vu=(0.15, 0.50), n_eject=100, eject_vr=(0.4, 1.3), eject_vu=(0.15, 0.60),
                 eject_r=(0.0015, 0.0035), eject_t=(0.0, 0.14), seed=237),
        ],
        puff=dict(n=40, vr=(0.25, 0.70), vu=(0.08, 0.35), r=(0.0015, 0.0040), haze=0.08, seed=281),
        splats=[
            dict(R=0.30, irregular=0.08, fingers=0, finger_len=0.0, n_spray=60, drop_r=0.004, sheet=0.7,
                 spray_vr=(0.6, 1.6), spray_tl=(0.08, 0.30), spray_r=(0.0012, 0.0030), seed=291),
            dict(R=0.24, irregular=0.15, fingers=24, finger_len=0.025, n_spray=40, drop_r=0.004,
                 spray_vr=(0.6, 1.5), spray_tl=(0.08, 0.28), spray_r=(0.0012, 0.0030), seed=292),
        ],
        ripples=dict(width=0.9, alpha=0.9),
        jet=dict(H=0.18, rb=0.010, drop=0.008, crown=True, seed=272),
        drip_jets=0.35,
    ),
}


# =====================================================================================================================
# Streaks: rain_streaks.png (8 tiles of 64 x 512, side by side)
#   0-4 crisp streaks (tail at the top, head = the drop at the bottom), 5-6 out-of-focus (bokeh) streaks,
#   7 = the head-on drop "dot" in its top 64 x 64 square (UV: x 7/8..1, y 0..1/8).
# A streak is what a camera sees of a round drop moving during the exposure: a disk swept along its path.
# =====================================================================================================================

STREAK_TILE_W, STREAK_TILE_H = 64, 512


def swept_disk(w, h, rd, y0, y1, rim=0.0):
    """Coverage of a disk of radius rd px moving from y0 to y1 (px) during the exposure, peak 1."""
    x = np.arange(w) + 0.5 - 0.5 * w
    du = 0.25
    u = np.arange(-rd - 2.0, rd + 2.0 + du, du)
    U, Xg = np.meshgrid(u, x, indexing='ij')
    rho = np.hypot(Xg, U) / rd
    D = np.clip((1.0 - rho) * rd / 0.8 + 0.5, 0.0, 1.0)
    if rim > 0.0:
        D = D * (1.0 + rim * np.exp(-0.5 * ((rho - 0.88) / 0.07) ** 2))
    F = np.cumsum(D, axis=0) * du
    y = np.arange(h) + 0.5
    out = np.empty((h, w))
    for j in range(w):
        f = F[:, j]
        out[:, j] = np.interp(y - y0, u, f, left=0.0, right=f[-1]) - np.interp(y - y1, u, f, left=0.0, right=f[-1])
    return out / max(out.max(), 1e-9)


def edge_window(w):
    x = (np.arange(w) + 0.5) / w - 0.5
    return smoothstep(0.5, 0.42, np.abs(x))[None, :]


def streak_tile(st, i, seed):
    w, h = STREAK_TILE_W, STREAK_TILE_H
    rng = np.random.default_rng(seed)
    rd = rng.uniform(*st['rd'])
    y0, y1 = 8.0 + rd, h - 6.0 - rd
    a = swept_disk(w, h, rd, y0, y1)
    y = np.arange(h) + 0.5
    t = np.clip((y - y0) / (y1 - y0), 0.0, 1.0)              # 0 = tail end (top), 1 = head (bottom)
    mod = 0.82 + 0.18 * t ** 0.7
    mod *= 0.12 + 0.88 * smoothstep(0.0, st['tails'][i], t)
    # drop oscillation: two modes at incommensurate rates, small amplitude, slowly varying envelope
    env = 0.6 + 0.4 * np.sin(TAU * rng.uniform(0.3, 0.8) * t + rng.uniform(0, TAU))
    for amp, freq in ((st['modes'], rng.uniform(3.5, 6.5)), (st['modes'] * 0.5, rng.uniform(8.0, 13.0))):
        mod *= 1.0 + amp * env * np.sin(TAU * freq * t + rng.uniform(0, TAU))
    lat = rng.random(12)
    mod *= 1.0 + 0.06 * (np.interp(t * 11.0, np.arange(12), lat) - 0.5)
    a = a * mod[:, None]
    lum = np.repeat((0.84 + 0.16 * t)[:, None], w, axis=1)
    if st['glint'] > 0.0 and i == 2:
        x = np.arange(w) + 0.5 - 0.5 * w
        gl = st['glint'] * np.exp(-0.5 * ((y - (y1 - 0.4 * rd)) / (0.5 * rd)) ** 2)[:, None] * np.exp(-0.5 * (x / (0.5 * rd)) ** 2)[None, :]
        a = a + gl * (1.0 - a)
        lum = np.maximum(lum, np.where(gl > 0.03, 1.0, 0.0))
    a = gaussian_blur_1d(gaussian_blur_1d(a, st['blur'], 1, False), 1.5, 0, False) * edge_window(w)
    a = a / a.max() * st['peak']
    return np.dstack([lum, lum, lum, a])


def bokeh_tile(seed, rd, rim, blur, peak):
    """A drop close to the lens: a big out-of-focus disk swept along its path."""
    w, h = STREAK_TILE_W, STREAK_TILE_H
    rng = np.random.default_rng(seed)
    y0, y1 = 6.0 + rd, h - 6.0 - rd
    a = swept_disk(w, h, rd, y0, y1, rim)
    y = np.arange(h) + 0.5
    t = np.clip((y - y0) / (y1 - y0), 0.0, 1.0)
    mod = (0.82 + 0.18 * t) * (0.35 + 0.65 * smoothstep(0.0, 0.12, t))
    mod *= 1.0 + 0.04 * np.sin(TAU * rng.uniform(1.5, 3.0) * t + rng.uniform(0, TAU))
    a = blur2(a * mod[:, None], blur) * edge_window(w)
    a = a / a.max() * peak
    lum = np.full((h, w), 0.92)
    return np.dstack([lum, lum, lum, a])


def dot_tile():
    w, h = STREAK_TILE_W, STREAK_TILE_H
    out = np.zeros((h, w, 4))
    out[..., :3] = 1.0
    c = (np.arange(w) + 0.5) / w - 0.5
    xx, yy = np.meshgrid(c, c)
    rr = np.hypot(xx, yy)
    a = np.exp(-0.5 * (rr / 0.12) ** 2) * smoothstep(0.5, 0.42, rr)
    hl = np.exp(-0.5 * (np.hypot(xx + 0.04, yy + 0.05) / 0.04) ** 2)
    a = np.clip(a + 0.15 * hl, 0.0, 1.0)
    out[:w, :, 3] = a / a.max()
    out[:w, :, 0:3] = (0.88 + 0.12 * hl)[..., None]
    return out


def build_streaks(style):
    st = STYLES[style]['streaks']
    base = sum(map(ord, style)) * 7
    tiles = [streak_tile(st, i, base + 101 + i) for i in range(5)]
    tiles.append(bokeh_tile(base + 201, 24.0, 0.35, 1.5, 0.60))
    tiles.append(bokeh_tile(base + 202, 20.0, 0.0, 3.5, 0.55))
    tiles.append(dot_tile())
    return np.concatenate(tiles, axis=1)


# =====================================================================================================================
# Cards (mid rain, 10-45 m) and curtains (far rain, 35-220 m): 4 tiles of 256 x 1024 side by side, tileable in V.
# The texture scrolls down at the fall speed; fs_rain_soft fades the sides (local u) and the top (world height).
# =====================================================================================================================

def streak_column(L, x, y0, length, sigma, alpha, top=0.35, bot=0.07, wobble=0.0, rng=None, lum_tail=0.84, lum_head=1.0):
    h, w = L.h, L.w
    xa = max(0, int(x - 4.0 * sigma - 1))
    xb = min(w, int(x + 4.0 * sigma + 2))
    if xa >= xb:
        return
    cols = np.arange(xa, xb)
    across = np.exp(-0.5 * ((cols + 0.5 - x) / sigma) ** 2)
    rows = np.arange(h)
    tt = ((rows + 0.5 - y0) % h) / length                      # wraps: the tile repeats in V
    valid = tt <= 1.0
    tt = np.where(valid, tt, 0.0)
    along = smoothstep(0.0, top, tt) * smoothstep(1.0, 1.0 - bot, tt) * (0.7 + 0.3 * tt)
    if wobble > 0.0 and rng is not None:
        along *= 1.0 + wobble * np.sin(TAU * rng.uniform(2.0, 5.0) * tt + rng.uniform(0, TAU))
    along = np.where(valid, along, 0.0)
    r = np.nonzero(along > 1e-4)[0]
    if len(r) == 0:
        return
    cov = alpha * along[r][:, None] * across[None, :]
    lum = (lum_tail + (lum_head - lum_tail) * tt[r])[:, None] * np.ones((1, len(cols)))
    L.over_idx(cov, lum, r, cols)


def card_tile(cs, seed, count, faint_count):
    w, h = 256, 1024
    rng = np.random.default_rng(seed)
    L = Layer(w, h)
    for _ in range(faint_count):                                  # faint thin streaks: depth inside the card
        streak_column(L, rng.uniform(0.04, 0.96) * w, rng.uniform(0, h), rng.uniform(0.5, 0.9) * cs['length'][0] * 1.2,
                      cs['sigma'][0] * rng.uniform(0.7, 0.95), rng.uniform(0.25, 0.45) * cs['alpha'][0], top=0.4, bot=0.08)
    xs = (np.arange(count) + rng.uniform(0.15, 0.85, count)) / count  # stratified x so streaks don't bunch up
    rng.shuffle(xs)
    lo, hi = cs['alpha']
    for i in range(count):
        streak_column(L, (0.05 + 0.90 * xs[i]) * w, rng.uniform(0, h), rng.uniform(*cs['length']), rng.uniform(*cs['sigma']),
                      lo + (hi - lo) * rng.random() ** 0.7, top=rng.uniform(0.25, 0.45), bot=rng.uniform(0.05, 0.08),
                      wobble=cs['wobble'], rng=rng)
    return L.rgba()


def curtain_tile(cs, seed, count):
    w, h = 256, 1024
    rng = np.random.default_rng(seed)
    L = Layer(w, h)
    for _ in range(count):
        streak_column(L, rng.uniform(0.02, 0.98) * w, rng.uniform(0, h), rng.uniform(*cs['length']), rng.uniform(*cs['sigma']),
                      rng.uniform(*cs['alpha']), top=0.5, bot=0.3, lum_tail=0.92, lum_head=0.92)
    s = gaussian_blur_1d(L.a, cs['blur_v'], 0, True)               # vertical: wraps (tileable)
    s = gaussian_blur_1d(s, 0.6, 1, False)
    s = np.clip(s / np.percentile(s, 99.8), 0.0, 1.2)
    veil = gaussian_blur_1d(gaussian_blur_1d(s, 12.0, 0, True), 8.0, 1, False)   # the drops too small to resolve
    veil = veil / max(veil.mean(), 1e-6)
    u = ((np.arange(w) + 0.5) / w)[None, :] * np.ones((h, 1))
    v = ((np.arange(h) + 0.5) / h)[:, None] * np.ones((1, w))
    dens = 0.6 + 0.4 * stretch(fbm(rng, u, v, 3, 2, octaves=2), 1.3)  # gentle large-scale density, tileable in V
    a = np.clip((0.55 * s + 0.18 * cs['veil'] * veil) * dens, 0.0, 1.0)
    lum = 0.88 + 0.12 * a
    return np.dstack([lum, lum, lum, a])


def dist_level_tiles(cs, seed, counts, faints):
    """Nested density for distant rain: level 0 is the sparse base, every later level holds only the EXTRA streaks
    that take the density to the next step (x1, x2, x4). Drawn over each other the levels add streaks, so fading a
    level in never dims the streaks already there. Tiles wrap in U and V: rings repeat them side by side."""
    w, h = 256, 1024
    rng = np.random.default_rng(seed)
    lo, hi = cs['alpha']
    out = []
    for count, faint in zip(counts, faints):
        L = Layer(w, h)
        def wrapped(x, *a, **k):
            s = int(rng.integers(1 << 31))
            reach = 4.0 * a[2] + 2.0
            for dx in (0.0, -w, w):
                if 0.0 <= x + dx + reach and x + dx - reach <= w:
                    k2 = dict(k)
                    if 'rng' in k2:
                        k2['rng'] = np.random.default_rng(s)        # identical wobble on the wrapped copy
                    streak_column(L, x + dx, *a, **k2)
        for _ in range(faint):                                      # faint thin streaks: depth inside the sheet
            wrapped(rng.uniform(0, w), rng.uniform(0, h), rng.uniform(0.5, 0.9) * cs['length'][0] * 1.2,
                    cs['sigma'][0] * rng.uniform(0.7, 0.95), rng.uniform(0.25, 0.45) * cs['alpha'][0], top=0.4, bot=0.08)
        xs = (np.arange(count) + rng.uniform(0.15, 0.85, count)) / count   # stratified per level: even spread
        xs = (xs + rng.uniform()) % 1.0      # random phase: the levels' cell borders never line up at the tile edge
        rng.shuffle(xs)
        for i in range(count):
            wrapped(xs[i] * w, rng.uniform(0, h), rng.uniform(*cs['length']), rng.uniform(*cs['sigma']),
                    lo + (hi - lo) * rng.random() ** 0.7, top=rng.uniform(0.25, 0.45), bot=rng.uniform(0.05, 0.08),
                    wobble=cs['wobble'], rng=rng)
        out.append(L.rgba())
    return out


def build_dist_levels(style):
    """rain_dist_d1 (base), rain_dist_e2, rain_dist_e3 (extras): 4 variants of 256 x 1024 side by side each."""
    cs = STYLES[style]['cards']
    base = sum(map(ord, style)) * 17
    per_variant = [dist_level_tiles(cs, base + 501 + i, (c, c, 2 * c), (f, f, 2 * f))
                   for i, (c, f) in enumerate(zip(cs['counts'], cs['faint']))]
    return [np.concatenate([v[lvl] for v in per_variant], axis=1) for lvl in range(3)]


def build_cards(style):
    cs = STYLES[style]['cards']
    base = sum(map(ord, style)) * 11
    return np.concatenate([card_tile(cs, base + 301 + i, c, f) for i, (c, f) in enumerate(zip(cs['counts'], cs['faint']))], axis=1)


def build_curtains(style):
    cs = STYLES[style]['curtains']
    base = sum(map(ord, style)) * 13
    return np.concatenate([curtain_tile(cs, base + 401 + i, c) for i, c in enumerate(cs['counts'])], axis=1)


# =====================================================================================================================
# Splashes: rain_splashes.png, 8 x 8 cells of 128 px.
#   rows 0-2  splash A, B, C on hard ground (upright, 8 frames; ground contact at (0.5, 0.78) of the cell)
#   row 3     soft ground (dirt, grass; upright, 8 frames, contact at (0.5, 0.78))
#   rows 4-5  splat A, B (flat on the surface, 8 frames, centre of the cell)
#   row 6     ripple rings, 8 variants, ONE frame each: the CPU grows and fades the sprite (smooth, no flipbook steps)
#   row 7     drop into standing water (upright, 8 frames, contact at (0.5, 0.78))
# =====================================================================================================================

CELL = 128
SS = 4                     # supersampling
UPRIGHT_ANCHOR = (0.5, 0.78)
FRAMES = 8
SHUTTER = 0.55             # exposure as a fraction of one flipbook frame
SUBFRAMES = 6              # moments averaged inside the exposure
GRAVITY = 3.3              # cell units per life^2: a 12 cm cell and a 0.2 s splash give real gravity
SQUASH = 0.30              # vertical scale of the ground plane: the camera looks down ~17 degrees
SOFTEN = 1.2               # final optical softening, supersampled pixels


def frame_time(f):
    return (f + 0.5) / FRAMES


def proj(cx, cy, S, x, y, z, squash=SQUASH):
    """3D splash space (x right, y up, z toward the camera) to cell pixels."""
    return cx + x * S, cy + (z * squash - y) * S


def ballistic(x0, y0, z0, vx, vy, vz, tau):
    return x0 + vx * tau, y0 + vy * tau - 0.5 * GRAVITY * tau * tau, z0 + vz * tau


def land_time(y0, vy):
    return (vy + math.sqrt(max(vy * vy + 2.0 * GRAVITY * y0, 0.0))) / GRAVITY


def clamp_reach(drops, reach=0.43, near=0.15):
    """Keep every droplet's landing point inside the cell."""
    out = []
    for d in drops:
        td, x, y, z, vx, vy, vz = d[:7]
        tl = land_time(y, vy)
        k = 1.0
        if abs(vx) * tl > 1e-6 and abs(x + vx * tl) > reach:
            k = min(k, max(0.0, (reach - abs(x)) / (abs(vx) * tl)))
        if vz * tl > 1e-6 and (z + vz * tl) * SQUASH > near:
            k = min(k, max(0.0, (near / SQUASH - z) / (vz * tl)))
        out.append([td, x, y, z, vx * k, vy, vz * k] + list(d[7:]))
    return out


def draw_particles(L, cx, cy, S, drops, ta, tb, A, speck=True):
    """Ballistic droplets [td, x, y, z, vx, vy, vz, radius, lum, alpha] over the exposure [ta, tb]: motion-blurred,
    sub-pixel ones get their true (small) coverage. A landed droplet leaves a brief speck."""
    if A <= 1e-3:
        return
    span = max(tb - ta, 1e-6)
    for (td, x0, y0, z0, vx, vy, vz, rad, lum, al) in drops:
        if td >= tb:
            continue
        tl = land_time(y0, vy)
        r = rad * S
        rr = max(r, 0.8)
        area = (r / rr) ** 2
        a0, a1 = max(ta, td), min(tb, td + tl)
        if a1 > a0:
            X0, Y0 = proj(cx, cy, S, *ballistic(x0, y0, z0, vx, vy, vz, a0 - td))
            X1, Y1 = proj(cx, cy, S, *ballistic(x0, y0, z0, vx, vy, vz, a1 - td))
            length = math.hypot(X1 - X0, Y1 - Y0)
            cov = (a1 - a0) / span * ((2.0 * rr + 1.0) / (2.0 * rr + 1.0 + length)) ** 0.85
            capsule(L, X0, Y0, X1, Y1, rr, A * al * area * cov, lum)
        land = td + tl
        if speck and tb > land and ta < land + 0.08:
            k = (max(ta, land) - land) / 0.08
            X, Y = proj(cx, cy, S, *ballistic(x0, y0, z0, vx, vy, vz, tl))
            vis = min(1.0, (tb - land) / span)
            blob(L, X, Y, rr * 1.4, rr * 0.8, 0.5 * A * al * area * (1.0 - k) * vis, lum)


class Crown:
    """Drop hitting a wet hard surface, seen from slightly above: a thin see-through wall rises from the contact,
    its thickened rim breaks into fingers and beads, droplets are flung from the finger tips, fine spray leaves the
    rim, and a flat fan of tiny droplets shoots out at the moment of impact. With H small and no fingers it becomes a
    prompt splash (the 'spray' style); with haze it hangs a fine mist (the 'fine' style)."""

    def __init__(self, R, H, flare=0.3, lean=0.0, fingers=0, finger_len=0.0, tilt=0.5, drop_r=0.005,
                 sheet=1.0, rim=1.0, rim_break=0.0, flash=1.0, haze=0.0,
                 n_spray=30, spray_vr=(0.12, 0.5), spray_vu=(0.3, 1.1), spray_r=(0.0016, 0.0042), spray_t=(0.03, 0.32),
                 n_eject=16, eject_vr=(0.7, 1.4), eject_vu=(0.06, 0.35), eject_r=(0.0012, 0.0028), eject_t=(0.0, 0.05),
                 seed=1):
        rng = np.random.default_rng(seed)
        self.R, self.H, self.flare, self.lean = R, H, flare, lean
        self.sheet_a, self.rim_a, self.rim_break, self.flash_s, self.haze = sheet, rim, rim_break, flash, haze
        self.rw0 = 0.0042
        self.h_noise = harmonics(rng, 0.10, 3, 16)
        self.rw_noise = harmonics(rng, 0.6, 2, 14)
        self.rb_noise = harmonics(rng, 0.5, 2, 12)
        self.bead_noise = harmonics(rng, 1.0, 12, 40)
        self.film_noise = harmonics(rng, 0.12, 2, 9)
        self.film_edge = harmonics(rng, 1.0, 3, 14)
        self.flow1 = rng.random((4, 24))
        self.flow2 = rng.random((8, 56))
        self.holes = rng.random((6, 40))
        self.haze_blobs = [(rng.uniform(-0.04, 0.04), rng.uniform(-0.015, 0.02), rng.uniform(0.7, 1.2)) for _ in range(3)]
        n = fingers
        self.f_th = rng.uniform(0.0, TAU) + (np.arange(n) + rng.uniform(-0.4, 0.4, n)) * (TAU / max(n, 1))
        lens = np.clip(rng.lognormal(0.0, 0.5, n), 0.2, 2.4) * finger_len
        lens[rng.random(n) < 0.2] = 0.0
        self.f_len = lens
        self.f_bump = 0.14 * np.minimum(1.0, lens / finger_len) if finger_len > 0 else np.zeros(n)
        self.f_tilt = tilt + rng.uniform(-0.2, 0.2, n)
        self.f_t0 = rng.uniform(0.10, 0.20, n)
        self.f_td = rng.uniform(0.30, 0.50, n)
        self.f_w = rng.uniform(0.75, 1.25, n)

        drops = []
        for k in range(n):                                          # droplets pinched off the finger tips
            if lens[k] < 0.35 * finger_len or rng.random() < 0.15:
                continue
            td = float(self.f_td[k])
            _, _, tip, d = self.finger_geom(k, td)
            v = d / np.linalg.norm(d) * rng.uniform(0.35, 0.9) + np.array([0.0, rng.uniform(0.0, 0.25), 0.0])
            rad = drop_r * rng.uniform(0.7, 1.3)
            drops.append([td, *tip, *v, rad, 1.0, 0.95])
            if rng.random() < 0.5:
                drops.append([td + 0.025, *tip, *(v * 0.85), rad * 0.5, 1.0, 0.9])
        for _ in range(n_spray):                                    # fine spray from the rim while it rises
            td = rng.uniform(*spray_t)
            th = rng.uniform(0.0, TAU)
            r = self.base_r(td) * (1.0 + self.flare_at(td))
            h = float(self.h_at(np.array([th]), td)[0])
            vr, vu = rng.uniform(*spray_vr), rng.uniform(*spray_vu)
            drops.append([td, r * math.cos(th) + lean * self.hbar(td), h, r * math.sin(th),
                          vr * math.cos(th) + 0.5 * lean * vr, vu, vr * math.sin(th),
                          power_size(rng, *spray_r), rng.uniform(0.85, 1.0), 0.9])
        for _ in range(n_eject):                                    # prompt ejecta: flat fast fan from the contact line
            td = rng.uniform(*eject_t)
            th = rng.uniform(0.0, TAU)
            r0 = R * (0.25 + 0.6 * math.sqrt(td))
            vr, vu = rng.uniform(*eject_vr), rng.uniform(*eject_vu)
            drops.append([td, r0 * math.cos(th), 0.004, r0 * math.sin(th),
                          vr * math.cos(th) + lean * vr, vu, vr * math.sin(th),
                          power_size(rng, *eject_r), rng.uniform(0.85, 1.0), 0.85])
        self.drops = clamp_reach(drops)

    # ---- geometry over the splash life t in [0, 1] ----
    def base_r(self, t):
        return self.R * (0.35 + 0.65 * math.sqrt(min(max(t, 0.0) / 0.6, 1.0)))

    def hbar(self, t):
        return self.H * math.sin(math.pi * t / 0.7) ** 0.8 if 0.0 < t < 0.7 else 0.0

    def flare_at(self, t):
        return self.flare + 1.1 * (1.0 - sstep(0.0, 0.38, t))

    def h_at(self, th, t):
        th = np.asarray(th, dtype=np.float64)
        bump = np.zeros_like(th)
        for k in range(len(self.f_th)):
            if self.f_bump[k] > 0.0:
                bump += self.f_bump[k] * np.exp(-0.5 * (wrap_angle(th - self.f_th[k]) / 0.07) ** 2)
        return self.hbar(t) * (1.0 + self.h_noise(th) + bump * sstep(0.08, 0.25, t))

    def finger_len_at(self, k, t):
        return float(self.f_len[k] * smoothstep(self.f_t0[k], self.f_t0[k] + 0.14, t)
                     * (1.0 - 0.6 * smoothstep(self.f_td[k] + 0.02, self.f_td[k] + 0.15, t))
                     * (1.0 - smoothstep(0.55, 0.70, t)))

    def finger_geom(self, k, t):
        th = float(self.f_th[k])
        hb = self.hbar(t)
        rr1 = self.base_r(t) * (1.0 + self.flare_at(t))
        root = np.array([rr1 * math.cos(th) + self.lean * hb, float(self.h_at(np.array([th]), t)[0]), rr1 * math.sin(th)])
        l = self.finger_len_at(k, t)

        def dvec(phi):
            return np.array([math.sin(phi) * math.cos(th) + 0.8 * self.lean * math.cos(phi), math.cos(phi), math.sin(phi) * math.sin(th)])

        d2 = dvec(self.f_tilt[k] + 0.35)                           # fingers curl outward
        mid = root + dvec(self.f_tilt[k]) * l * 0.55
        tip = mid + d2 * l * 0.45
        return root, mid, tip, d2

    # ---- drawing ----
    def body(self, L, cx, cy, S, t, A):
        A *= 1.0 - sstep(0.80, 1.0, t)
        if A <= 1e-3:
            return
        if self.haze > 0.0:
            grow = min(t / 0.5, 1.0)
            for ox, oy, sc in self.haze_blobs:
                blob(L, cx + ox * grow * S, cy - (0.012 + (0.035 + oy) * grow) * S, (0.03 + 0.11 * grow) * sc * S,
                     (0.018 + 0.045 * grow) * sc * S, 0.5 * self.haze * A * (1.0 - t) ** 1.2, 0.92)
        self.draw_film(L, cx, cy, S, t, A)
        if t < 0.11:
            k = t / 0.11
            fs = self.flash_s
            blob(L, cx, cy - 0.006 * S, (0.018 + 0.012 * k) * fs * S, (0.012 + 0.006 * k) * fs * S, 0.95 * A * (1.0 - k) ** 0.7, 1.0)
        hb = self.hbar(t)
        if hb * S < 1.5:
            return
        r = self.base_r(t)
        fl = self.flare_at(t)
        rr1 = r * (1.0 + fl)
        ext = rr1 + abs(self.lean) * hb + 0.03
        g = region(L, cx - ext * S, cy - (hb * 1.35 + rr1 * SQUASH + 0.03) * S, cx + ext * S, cy + (rr1 * SQUASH + 0.03) * S)
        if g is None:
            return
        ya, xa, xs, ys = g
        X = (xs - cx) / S
        Yd = (cy - ys) / S
        sheet_fade = 1.0 - sstep(0.48, 0.70, t)
        rim_fade = 1.0 - sstep(0.56, 0.74, t)
        rupture = sstep(0.28, 0.62, t) * 0.75
        brk = max(sstep(0.26, 0.55, t), self.rim_break)
        for half in (-1.0, 1.0):                                   # back half first, the front half over it
            v = np.clip(Yd / hb, 0.0, 1.3)
            for _ in range(5):                                      # invert the wall's projection
                vc = np.clip(v, 0.0, 1.0)
                rr = r * (1.0 + fl * vc)
                c = (X - self.lean * vc * hb) / rr
                cc = np.clip(c, -1.0, 1.0)
                sn = half * np.sqrt(1.0 - cc * cc)
                th = np.arctan2(sn, cc)
                hth = np.maximum(self.h_at(th, t), 1e-5)
                v = (Yd + rr * sn * SQUASH) / hth
            side = smoothstep(1.0, 0.93, np.abs(c))
            ev = 1.0 / (hth * S)
            top = 1.0 - smoothstep(1.0 - ev, 1.0 + ev, v)
            bottom = smoothstep(0.0, 0.15, v)
            u = (th / TAU) % 1.0
            vcl = np.clip(v, 0.0, 1.0)
            flow = 0.6 * noise_at(self.flow1, u * 24, vcl * 4 - t * 3) + 0.4 * noise_at(self.flow2, u * 56, vcl * 8 - t * 6)
            keep = 1.0
            if rupture > 0.0:
                thr = rupture * (0.3 + 0.7 * vcl)
                keep = smoothstep(thr - 0.08, thr + 0.08, noise_at(self.holes, u * 40, vcl * 6))
            fres = 0.25 + 0.55 * np.abs(cc) ** 4                    # grazing view at the sides: more opaque
            far = 0.7 if half < 0 else 1.0
            sheet = (0.32 * self.sheet_a * A * sheet_fade * far) * fres * (0.35 + 0.65 * flow) * (0.6 + 0.4 * vcl) * side * top * bottom * keep
            L.over(sheet, 0.76 + 0.2 * flow, ya, xa)
            rw = self.rw0 * (1.0 + self.rw_noise(th))
            rimv = np.exp(-0.5 * ((v - 1.0) * hth / rw) ** 2) * (v > 0.4)
            bright = np.clip(0.75 + self.rb_noise(th), 0.25, 1.0)
            beads = smoothstep(-0.1, 0.45, self.bead_noise(th))
            rim = (0.9 * self.rim_a * A * rim_fade * far) * rimv * bright * (1.0 - brk * (1.0 - beads)) * side * (0.55 + 0.45 * np.abs(cc))
            if rupture > 0.0:
                rim = rim * np.sqrt(keep)
            L.over(rim, 1.0, ya, xa)
            self.draw_fingers(L, cx, cy, S, t, A * far, half)

    def draw_film(self, L, cx, cy, S, t, A):
        if t >= 0.4:
            return
        rf = self.R * (0.30 + 1.0 * math.sqrt(t))
        g = region(L, cx - rf * 1.3 * S - 3, cy - rf * 1.3 * SQUASH * S - 3, cx + rf * 1.3 * S + 3, cy + rf * 1.3 * SQUASH * S + 3)
        if g is None:
            return
        ya, xa, xs, ys = g
        dx = (xs - cx) / S
        dy = (ys - cy) / (S * SQUASH)
        ang = np.arctan2(dy, dx)
        q = np.hypot(dx, dy) / (rf * (1.0 + self.film_noise(ang)))
        edge = np.exp(-0.5 * ((q - 0.92) / 0.14) ** 2) * smoothstep(-0.35, 0.5, self.film_edge(ang))
        fill = smoothstep(1.05, 0.7, q)
        L.over(A * (1.0 - t / 0.4) ** 1.5 * (0.10 * fill + 0.22 * edge) * self.rim_a, 0.9, ya, xa)

    def draw_fingers(self, L, cx, cy, S, t, A, half):
        for k in range(len(self.f_th)):
            if (math.sin(self.f_th[k]) < 0.0) != (half < 0.0):
                continue
            if self.finger_len_at(k, t) < 0.002:
                continue
            root, mid, tip, _ = self.finger_geom(k, t)
            p0, p1, p2 = (proj(cx, cy, S, *p) for p in (root, mid, tip))
            w = self.f_w[k] * S
            capsule(L, *p0, *p1, 0.0030 * w, 0.8 * A, 0.95)
            capsule(L, *p1, *p2, 0.0021 * w, 0.8 * A, 0.95)
            if t < self.f_td[k]:
                capsule(L, *p2, *p2, 0.0036 * w, 0.9 * A, 1.0)

    def parts(self, L, cx, cy, S, ta, tb, A):
        draw_particles(L, cx, cy, S, self.drops, ta, tb, A * (1.0 - sstep(0.80, 1.0, tb)))


class Puff:
    """Drop on soft ground (dirt, grass): no crown, a low dull spray and a faint haze."""

    def __init__(self, n, vr, vu, r, haze, seed):
        rng = np.random.default_rng(seed)
        self.haze = haze
        drops = []
        for _ in range(n):
            th = rng.uniform(0.0, TAU)
            a, b = rng.uniform(*vr), rng.uniform(*vu)
            drops.append([rng.uniform(0.0, 0.12), 0.025 * math.cos(th), 0.004, 0.025 * math.sin(th),
                          a * math.cos(th), b, a * math.sin(th), power_size(rng, *r), rng.uniform(0.68, 0.82), 0.8])
        self.drops = clamp_reach(drops)

    def body(self, L, cx, cy, S, t, A):
        A *= 1.0 - sstep(0.7, 1.0, t)
        if t < 0.1:
            blob(L, cx, cy - 0.01 * S, 0.02 * S, 0.012 * S, 0.5 * A * (1.0 - t / 0.1), 0.85)
        grow = min(t / 0.45, 1.0)
        blob(L, cx, cy - 0.022 * S, (0.04 + 0.10 * grow) * S, (0.02 + 0.03 * grow) * S, self.haze * A * (1.0 - t) ** 1.3, 0.8)

    def parts(self, L, cx, cy, S, ta, tb, A):
        draw_particles(L, cx, cy, S, self.drops, ta, tb, A * (1.0 - sstep(0.75, 1.0, tb)), speck=False)


class Jet:
    """Drop into standing water: rings spread, a small crown, then a thin column rises and pinches off a droplet."""
    TOP_T = 0.52

    def __init__(self, H, rb, drop, crown, seed):
        rng = np.random.default_rng(seed)
        self.Hj, self.rb, self.rt = H, rb, rb * 0.5
        self.crown = Crown(R=0.085, H=0.07, flare=0.35, fingers=12, finger_len=0.024, tilt=0.5, drop_r=0.0035,
                           n_spray=12, n_eject=10, seed=seed + 1) if crown else None
        self.rmod = harmonics(rng, 0.03, 2, 8)
        self.wob = rng.uniform(0.0, TAU)
        ht = self.jet_h(self.TOP_T)
        drops = [[self.TOP_T, 0.0, ht + self.rt, 0.0, 0.01, 0.5, 0.0, drop, 1.0, 0.95]]
        for _ in range(3):
            th = rng.uniform(0.0, TAU)
            drops.append([self.TOP_T + rng.uniform(0.02, 0.06), 0.0, ht * rng.uniform(0.75, 0.95), 0.0, 0.08 * math.cos(th),
                          rng.uniform(0.2, 0.45), 0.08 * math.sin(th), drop * rng.uniform(0.3, 0.45), 1.0, 0.9])
        self.drops = clamp_reach(drops)

    def jet_h(self, t):
        return self.Hj * math.sin(math.pi * min(max((t - 0.18) / 0.62, 0.0), 1.0)) ** 0.9

    def body(self, L, cx, cy, S, t, A):
        A *= 1.0 - sstep(0.82, 1.0, t)
        for t0, amp in ((0.0, 1.0), (0.14, 0.6), (0.30, 0.4)):
            if t > t0:
                rr = (0.04 + 0.30 * math.sqrt(t - t0)) * S
                fade = amp * (1.0 - t) ** 1.3
                ring(L, cx, cy, rr * 0.93, SQUASH, 0.006 * S, 0.30 * A * fade, 0.35, rmod=self.rmod)   # trough
                ring(L, cx, cy, rr, SQUASH, 0.0045 * S, 0.55 * A * fade, 1.0, rmod=self.rmod)        # crest
        if self.crown is not None and t < 0.3:
            self.crown.body(L, cx, cy, S, t / 0.3 * 0.75, 0.9 * A)
        elif t < 0.1:
            blob(L, cx, cy - 0.004 * S, 0.014 * S, 0.008 * S, 0.8 * A * (1.0 - t / 0.1), 1.0)
        hj = self.jet_h(t) * (1.0 - 0.15 * sstep(self.TOP_T - 0.02, self.TOP_T + 0.04, t))
        if hj * S > 3.0:
            self.column(L, cx, cy, S, t, A, hj)

    def column(self, L, cx, cy, S, t, A, hj):
        rb, rt = self.rb, self.rt
        g = region(L, cx - 0.05 * S, cy - (hj + rt + 0.01) * S, cx + 0.05 * S, cy + 0.01 * S)
        if g is None:
            return
        ya, xa, xs, ys = g
        X = (xs - cx) / S
        Yd = (cy - ys) / S
        v = Yd / hj
        vc = np.clip(v, 0.0, 1.0)
        rad = rb + (rt - rb) * vc + 0.9 * rb * np.exp(-vc / 0.07)
        dx = X - 0.003 * np.sin(TAU * 1.4 * vc + self.wob + 6.0 * t) * vc
        q = np.where(v <= 1.0, np.abs(dx) / rad, np.hypot(dx, Yd - hj) / rt)     # rounded top
        edge = np.clip((1.0 - q) * np.where(v <= 1.0, rad, rt) * S + 0.5, 0.0, 1.0)
        bottom = smoothstep(-0.01, 0.05, v)
        L.over(0.9 * A * (0.24 + 0.5 * np.clip(q, 0.0, 1.0) ** 3) * edge * bottom, 0.85, ya, xa)   # bright silhouette edges
        hl = 0.4 * np.exp(-0.5 * ((dx / rad + 0.42) / 0.13) ** 2) * edge * bottom * (v <= 1.0)
        L.over(A * hl, 1.0, ya, xa)

    def parts(self, L, cx, cy, S, ta, tb, A):
        A *= 1.0 - sstep(0.82, 1.0, tb)
        if self.crown is not None:
            draw_particles(L, cx, cy, S, self.crown.drops, ta / 0.3 * 0.75, tb / 0.3 * 0.75, 0.9 * A)
        draw_particles(L, cx, cy, S, self.drops, ta, tb, A)


class Splat:
    """Top-down impact: a thin lamella spreads over the surface, its rim breaks into fingers and beads, droplets fly
    outward and land as specks."""

    def __init__(self, R, irregular, fingers, finger_len, n_spray, drop_r, sheet=1.0,
                 spray_vr=(0.3, 0.8), spray_tl=(0.05, 0.16), spray_r=(0.0015, 0.0035), seed=1):
        rng = np.random.default_rng(seed)
        self.R, self.sheet_a = R, sheet
        self.rmod = harmonics(rng, irregular, 2, 9)
        self.rw_noise = harmonics(rng, 0.6, 2, 14)
        self.rb_noise = harmonics(rng, 0.5, 2, 12)
        self.bead = harmonics(rng, 1.0, 12, 44)
        self.flow = rng.random((5, 48))
        n = fingers
        self.f_th = rng.uniform(0.0, TAU) + (np.arange(n) + rng.uniform(-0.4, 0.4, n)) * (TAU / max(n, 1))
        lens = np.clip(rng.lognormal(0.0, 0.45, n), 0.2, 1.8) * finger_len
        lens[rng.random(n) < 0.2] = 0.0
        self.f_len = lens
        self.f_t0 = rng.uniform(0.06, 0.14, n)
        self.f_td = rng.uniform(0.20, 0.38, n)
        self.f_w = rng.uniform(0.75, 1.25, n)
        drops = []                                                  # (td, angle, r0, vr, flight time, radius, alpha)
        for k in range(n):
            if lens[k] < 0.35 * finger_len or rng.random() < 0.15:
                continue
            td = float(self.f_td[k])
            r0 = self.rim_at(self.f_th[k], td) + self.flen_at(k, td)
            drops.append([td, self.f_th[k] + rng.uniform(-0.03, 0.03), r0, rng.uniform(0.25, 0.6), rng.uniform(0.12, 0.35),
                          drop_r * rng.uniform(0.7, 1.3), 0.95])
        for _ in range(n_spray):
            td, th = rng.uniform(0.02, 0.18), rng.uniform(0.0, TAU)
            drops.append([td, th, self.rim_at(th, td), rng.uniform(*spray_vr), rng.uniform(*spray_tl),
                          power_size(rng, *spray_r), 0.85])
        for d in drops:
            if d[2] + d[3] * d[4] > 0.44:
                d[3] = max(0.0, (0.44 - d[2]) / d[4])
        self.drops = drops

    def rim_r(self, t):
        return self.R * (0.18 + 0.82 * math.sqrt(min(max(t, 0.0) / 0.45, 1.0)))

    def rim_at(self, th, t):
        return self.rim_r(t) * (1.0 + float(self.rmod(np.array([th]))[0]))

    def flen_at(self, k, t):
        return float(self.f_len[k] * smoothstep(self.f_t0[k], self.f_t0[k] + 0.12, t)
                     * (1.0 - 0.6 * smoothstep(self.f_td[k] + 0.02, self.f_td[k] + 0.12, t))
                     * (1.0 - smoothstep(0.42, 0.60, t)))

    def body(self, L, cx, cy, S, t, A):
        A *= 1.0 - sstep(0.85, 1.0, t)
        if t < 0.13:
            k = t / 0.13
            rr = (0.022 + 0.014 * k) * S
            blob(L, cx, cy, rr, rr, 0.9 * A * (1.0 - k) ** 0.7, 1.0)
        if t < 0.62:
            rl = self.rim_r(t)
            ext = rl * 1.25 + 0.02
            g = region(L, cx - ext * S, cy - ext * S, cx + ext * S, cy + ext * S)
            if g is not None:
                ya, xa, xs, ys = g
                dx = (xs - cx) / S
                dy = (ys - cy) / S
                ang = np.arctan2(dy, dx)
                rr = rl * (1.0 + self.rmod(ang))
                q = np.hypot(dx, dy) / rr
                fade = 1.0 - sstep(0.32, 0.62, t)
                flow = noise_at(self.flow, ((ang / TAU) % 1.0) * 48, q * 5 - t * 4)
                e = 1.0 / (rr * S)
                sheet = 0.13 * self.sheet_a * A * fade * smoothstep(0.3, 0.95, q) * (1.0 - smoothstep(1.0 - e, 1.0 + e, q)) * (0.35 + 0.65 * flow)
                L.over(sheet, 0.9, ya, xa)
                rw = 0.0045 * (1.0 + self.rw_noise(ang))
                brk = sstep(0.20, 0.45, t)
                rim = np.exp(-0.5 * ((q - 1.0) * rr / rw) ** 2) * np.clip(0.75 + self.rb_noise(ang), 0.25, 1.0)
                rim = rim * (1.0 - brk * (1.0 - smoothstep(-0.1, 0.45, self.bead(ang))))
                L.over(0.85 * A * fade * rim, 1.0, ya, xa)
        for k in range(len(self.f_th)):
            l = self.flen_at(k, t)
            if l < 0.002:
                continue
            th = float(self.f_th[k])
            r0 = self.rim_at(th, t)
            c, s = math.cos(th), math.sin(th)
            w = self.f_w[k] * S
            pm = (cx + c * (r0 + 0.55 * l) * S, cy + s * (r0 + 0.55 * l) * S)
            p1 = (cx + c * (r0 + l) * S, cy + s * (r0 + l) * S)
            capsule(L, cx + c * r0 * S, cy + s * r0 * S, *pm, 0.0030 * w, 0.8 * A, 0.95)
            capsule(L, *pm, *p1, 0.0020 * w, 0.8 * A, 0.95)
            if t < self.f_td[k]:
                capsule(L, *p1, *p1, 0.0034 * w, 0.9 * A, 1.0)

    def parts(self, L, cx, cy, S, ta, tb, A):
        A *= 1.0 - sstep(0.85, 1.0, tb)
        span = max(tb - ta, 1e-6)
        for (td, th, r0, vr, tl, rad, al) in self.drops:
            if td >= tb:
                continue
            r = rad * S
            rr = max(r, 0.8)
            area = (r / rr) ** 2
            c, s = math.cos(th), math.sin(th)
            a0, a1 = max(ta, td), min(tb, td + tl)
            if a1 > a0:
                ra, rb = r0 + vr * (a0 - td), r0 + vr * (a1 - td)
                cov = (a1 - a0) / span * ((2.0 * rr + 1.0) / (2.0 * rr + 1.0 + (rb - ra) * S)) ** 0.85
                capsule(L, cx + c * ra * S, cy + s * ra * S, cx + c * rb * S, cy + s * rb * S, rr, A * al * area * cov, 1.0)
            land = td + tl
            if tb > land:
                k = (max(ta, land) - land) / 0.3
                if k < 1.0:
                    rl = r0 + vr * tl
                    blob(L, cx + c * rl * S, cy + s * rl * S, rr * 1.3, rr * 1.3,
                         0.6 * A * al * area * (1.0 - k) ** 1.5 * min(1.0, (tb - land) / span), 1.0)


RIPPLES = [
    dict(rings=[(0.42, 1.0), (0.31, 0.55), (0.21, 0.30)], w=0.010, irr=0.012, light=0.75, gaps=0.0, seed=601),
    dict(rings=[(0.42, 1.0), (0.28, 0.50)], w=0.012, irr=0.018, light=0.80, gaps=0.0, seed=602),
    dict(rings=[(0.40, 1.0)], w=0.014, irr=0.010, light=0.70, gaps=0.0, seed=603),
    dict(rings=[(0.43, 1.0), (0.33, 0.62), (0.24, 0.38)], w=0.009, irr=0.040, light=0.75, gaps=0.0, seed=604),
    dict(rings=[(0.42, 1.0), (0.36, 0.72), (0.30, 0.48), (0.24, 0.28)], w=0.008, irr=0.014, light=0.70, gaps=0.0, seed=605),
    dict(rings=[(0.42, 1.0), (0.30, 0.55)], w=0.011, irr=0.020, light=0.80, gaps=0.6, seed=606),
    dict(rings=[(0.41, 1.0), (0.31, 0.55)], w=0.012, irr=0.055, light=0.80, gaps=0.3, seed=607),
    dict(rings=[(0.38, 1.0)], w=0.020, irr=0.010, light=0.65, gaps=0.0, seed=608),
]


def draw_ripple(L, cx, cy, S, P, style):
    """Capillary ring waves: a thin bright crest with a dimmer trough inside, brighter on the side facing the light."""
    rs = STYLES[style]['ripples']
    rng = np.random.default_rng(P['seed'])
    rmod = harmonics(rng, P['irr'], 2, 9)
    phi = rng.uniform(0.0, TAU)
    nz = harmonics(rng, 0.45, 3, 14)
    gk, gp = int(rng.integers(2, 5)), rng.uniform(0.0, TAU)

    def amod(ang):
        m = (1.0 - P['light']) + P['light'] * (0.5 + 0.5 * np.cos(ang - phi)) ** 1.5
        m = m * (1.0 + nz(ang))
        if P['gaps'] > 0.0:
            m = m * (1.0 - P['gaps'] * np.maximum(0.0, np.sin(gk * ang + gp)) ** 2)
        return np.clip(m, 0.0, 1.2)

    w = P['w'] * rs['width']
    for rc, amp in P['rings']:
        ring(L, cx, cy, (rc - 2.2 * w) * S, 1.0, w * 1.2 * S, 0.28 * amp * rs['alpha'], 0.30, rmod, amod)  # trough
        ring(L, cx, cy, rc * S, 1.0, w * S, 0.50 * amp * rs['alpha'], 1.0, rmod, amod)                    # crest


def render_items(w, h, items, T):
    """items: (obj, cx, cy, S, phase, life, alpha), far first. The frame at loop time T: bodies are averaged over
    SUBFRAMES moments of the exposure, droplets are drawn as streaks over the whole exposure."""
    span = SHUTTER / FRAMES
    acc = Layer(w, h)
    for k in range(SUBFRAMES):
        Tk = T + span * ((k + 0.5) / SUBFRAMES - 0.5)
        L = Layer(w, h)
        for obj, cx, cy, S, ph, life, al in items:
            t = ((Tk + ph) % 1.0) / life
            if t < 1.0:
                obj.body(L, cx, cy, S, t, al)
        acc.a += L.a / SUBFRAMES
        acc.p += L.p / SUBFRAMES
    for obj, cx, cy, S, ph, life, al in items:
        ta = ((T - 0.5 * span + ph) % 1.0) / life
        if ta < 1.0:
            obj.parts(acc, cx, cy, S, ta, ta + span / life, al)
    return acc


def finish(L):
    L.a = blur2(L.a, SOFTEN)
    L.p = blur2(L.p, SOFTEN)
    return L.downsampled(SS)


def upright_mask(L):
    u = (np.arange(L.w) + 0.5) / L.w
    v = (np.arange(L.h) + 0.5) / L.h
    L.mask((smoothstep(0.0, 0.05, u) * smoothstep(1.0, 0.95, u))[None, :] * (smoothstep(0.0, 0.05, v) * smoothstep(1.0, 0.97, v))[:, None])


def flat_mask(L):
    u = (np.arange(L.w) + 0.5) / L.w - 0.5
    v = (np.arange(L.h) + 0.5) / L.h - 0.5
    L.mask(smoothstep(0.5, 0.45, np.hypot(u[None, :], v[:, None])))


def build_splashes(style):
    st = STYLES[style]
    S = CELL * SS
    ax, ay = UPRIGHT_ANCHOR[0] * S, UPRIGHT_ANCHOR[1] * S

    def row(obj, cx, cy, mask):
        cells = []
        for f in range(FRAMES):
            L = render_items(S, S, [(obj, cx, cy, S, 0.0, 1.0, 1.0)], frame_time(f))
            mask(L)
            cells.append(finish(L).rgba())
        return np.concatenate(cells, axis=1)

    rows = [row(Crown(**P), ax, ay, upright_mask) for P in st['crowns']]
    rows.append(row(Puff(**st['puff']), ax, ay, upright_mask))
    rows += [row(Splat(**P), S / 2, S / 2, flat_mask) for P in st['splats']]
    cells = []
    for P in RIPPLES:
        L = Layer(S, S)
        draw_ripple(L, S / 2, S / 2, S, P, style)
        flat_mask(L)
        cells.append(finish(L).rgba())
    rows.append(np.concatenate(cells, axis=1))
    rows.append(row(Jet(**st['jet']), ax, ay, upright_mask))
    return np.concatenate(rows, axis=0)


# =====================================================================================================================
# Patches: rain_patches.png, 8 frames (columns) x 4 rows of 256 x 128 cells; each row loops seamlessly.
#   row 0 hard ground, row 1 water (rings + small jets), row 2 soft ground, row 3 glitter (far shimmer)
#   Upright billboards standing on the ground; the cell's lower part is the ground strip, further splashes sit higher
#   and smaller.
# =====================================================================================================================

PATCH_W, PATCH_H = 256, 128


class Drip:
    """A distant drop on standing water: spreading crest/trough rings, sometimes a short jet."""

    def __init__(self, jet, seed):
        rng = np.random.default_rng(seed)
        self.jet = jet
        self.rmod = harmonics(rng, 0.04, 2, 7)
        phi = rng.uniform(0.0, TAU)
        nz = harmonics(rng, 0.4, 3, 12)
        self.amod = lambda ang: np.clip((0.25 + 0.75 * (0.5 + 0.5 * np.cos(ang - phi)) ** 1.5) * (1.0 + nz(ang)), 0.0, 1.2)
        drops = []
        for _ in range(4):
            th = rng.uniform(0.0, TAU)
            a = rng.uniform(0.05, 0.25)
            drops.append([rng.uniform(0.0, 0.1), 0.0, 0.004, 0.0, a * math.cos(th), rng.uniform(0.2, 0.6), a * math.sin(th),
                          rng.uniform(0.003, 0.006), 1.0, 0.85])
        self.drops = clamp_reach(drops)

    def body(self, L, cx, cy, S, t, A):
        A *= 1.0 - sstep(0.8, 1.0, t)
        for t0, amp in ((0.0, 1.0), (0.15, 0.55)):
            if t > t0:
                r = (0.03 + 0.30 * math.sqrt(t - t0)) * S
                f = amp * (1.0 - t) ** 1.2
                ring(L, cx, cy, r * 0.9, 0.28, 0.010 * S, 0.28 * A * f, 0.3, self.rmod, self.amod)
                ring(L, cx, cy, r, 0.28, 0.007 * S, 0.55 * A * f, 1.0, self.rmod, self.amod)
        if t < 0.08:
            blob(L, cx, cy - 0.005 * S, 0.02 * S, 0.012 * S, 0.8 * A * (1.0 - t / 0.08), 1.0)
        if self.jet and 0.1 < t < 0.5:
            jh = 0.16 * math.sin(math.pi * (t - 0.1) / 0.4) * S
            capsule(L, cx, cy, cx, cy - jh, 0.011 * S, 0.55 * A, 0.9)

    def parts(self, L, cx, cy, S, ta, tb, A):
        draw_particles(L, cx, cy, S, self.drops, ta, tb, A * (1.0 - sstep(0.8, 1.0, tb)))


class Glint:
    def __init__(self, size):
        self.size = size

    def body(self, L, cx, cy, S, t, A):
        r = (0.012 + 0.012 * self.size) * S + 0.8
        blob(L, cx, cy, r, r * 0.8, 0.9 * A * math.sin(math.pi * t) ** 0.6, 1.0)

    def parts(self, L, cx, cy, S, ta, tb, A):
        pass


class Haze:
    def __init__(self, rx, ry, alpha):
        self.rx, self.ry, self.alpha = rx, ry, alpha

    def body(self, L, cx, cy, S, t, A):
        blob(L, cx, cy, self.rx, self.ry, self.alpha * A, 0.9)

    def parts(self, L, cx, cy, S, ta, tb, A):
        pass


def patch_items(style, kind, seed):
    st = STYLES[style]
    rng = np.random.default_rng(seed)
    W, unit = PATCH_W * SS, PATCH_H * SS

    def ds(v, v0, v1):
        return 0.45 + 0.55 * (v - v0) / (v1 - v0)

    items = []

    def phases(n):
        p = (np.arange(n) + rng.uniform(0.2, 0.8, n)) / n
        rng.shuffle(p)
        return p

    if kind == 'hard':
        ph = phases(16)
        for i in range(16):
            u, v = rng.uniform(0.07, 0.93), rng.uniform(0.55, 0.90)
            P = dict(st['crowns'][int(rng.integers(0, 3))])
            P['seed'] = P['seed'] + 1000 + i
            items.append((Crown(**P), u * W, v * unit, unit * 0.42 * ds(v, 0.55, 0.90) * rng.uniform(0.8, 1.2), ph[i], 0.5, 0.95))
    elif kind == 'water':
        ph = phases(16)
        for i in range(16):
            u, v = rng.uniform(0.07, 0.93), rng.uniform(0.55, 0.90)
            items.append((Drip(rng.random() < st['drip_jets'], seed + 50 + i), u * W, v * unit,
                          unit * 0.42 * ds(v, 0.55, 0.90) * rng.uniform(0.8, 1.2), ph[i], 0.85, 0.9))
    elif kind == 'soft':
        ph = phases(18)
        for i in range(18):
            u, v = rng.uniform(0.07, 0.93), rng.uniform(0.55, 0.90)
            P = dict(st['puff'])
            P['seed'] = P['seed'] + 1000 + i
            items.append((Puff(**P), u * W, v * unit, unit * 0.45 * ds(v, 0.55, 0.90) * rng.uniform(0.8, 1.2), ph[i], 0.45, 0.9))
    else:
        items.append((Haze(W * 0.45, unit * 0.13, 0.05), W * 0.5, unit * 0.72, unit, 0.0, 1.0001, 1.0))
        ph = phases(70)
        for i in range(70):
            u, v = rng.uniform(0.03, 0.97), rng.uniform(0.45, 0.93)
            items.append((Glint(rng.random()), u * W, v * unit, unit * 0.5 * ds(v, 0.45, 0.93), ph[i], 0.2, 1.0))
    items.sort(key=lambda it: it[2])                                # far (higher in the cell) first
    return items


def build_patches(style):
    W, H = PATCH_W * SS, PATCH_H * SS
    u = (np.arange(W) + 0.5) / W
    v = (np.arange(H) + 0.5) / H
    m = (smoothstep(0.0, 0.07, u) * smoothstep(1.0, 0.93, u))[None, :] * (smoothstep(0.02, 0.15, v) * smoothstep(1.0, 0.97, v))[:, None]
    base = sum(map(ord, style)) * 17
    rows = []
    for r, kind in enumerate(['hard', 'water', 'soft', 'glitter']):
        items = patch_items(style, kind, base + 700 + r)
        cells = []
        for f in range(FRAMES):
            L = render_items(W, H, items, frame_time(f))
            L.mask(m)
            cells.append(finish(L).rgba())
        rows.append(np.concatenate(cells, axis=1))
    return np.concatenate(rows, axis=0)


# =====================================================================================================================
# Mist (shared by all styles): rain_mist.png, 4 tiles of 256 x 256 side by side. Soft puffs with baked fade
# (fs_rain_soft also fades the sides).  0 round puff, 1 low wide bank, 2 wind-torn wisps, 3 dense small puff
# =====================================================================================================================

MISTS = [
    dict(rx=0.44, ry=0.40, cells=(4, 4), warp=0.12, ridge=0.0, density=0.85, seed=501),
    dict(rx=0.47, ry=0.24, cells=(4, 5), warp=0.10, ridge=0.0, density=0.80, seed=502),
    dict(rx=0.40, ry=0.27, cells=(3, 6), warp=0.32, ridge=0.0, density=0.75, seed=503),
    dict(rx=0.34, ry=0.30, cells=(4, 4), warp=0.06, ridge=0.0, density=1.00, seed=504),
]


def mist_tile(P):
    n = 256
    rng = np.random.default_rng(P['seed'])
    u = ((np.arange(n) + 0.5) / n)[None, :] * np.ones((n, 1))
    v = ((np.arange(n) + 0.5) / n)[:, None] * np.ones((1, n))
    wx = fbm(rng, u, v, 3, 3, octaves=3) - 0.5
    wy = fbm(rng, u, v, 3, 3, octaves=3) - 0.5
    uu = (u + P['warp'] * wx) % 1.0
    vv = (v + P['warp'] * wy) % 1.0
    detail = fbm(rng, uu, vv, P['cells'][0], P['cells'][1], octaves=5)
    if P['ridge'] > 0.0:
        detail = (1.0 - P['ridge']) * detail + P['ridge'] * (1.0 - np.abs(2.0 * detail - 1.0))
    edge_noise = fbm(rng, u, v, 4, 4, octaves=3) - 0.5
    rho = np.hypot((u - 0.5) / P['rx'], (v - 0.5) / P['ry']) * (1.0 + 0.45 * edge_noise)
    a = smoothstep(1.0, 0.25, rho) * (0.35 + 0.65 * stretch(detail, 1.5)) * P['density']
    a = a * smoothstep(1.0, 0.6, np.hypot(u - 0.5, v - 0.5) / 0.5)      # round window: zero before any tile edge
    a = np.clip(a ** 1.25 / max(1e-6, (a ** 1.25).max()) * 0.9, 0.0, 1.0)
    lum = 0.82 + 0.18 * (1.0 - v) * (0.7 + 0.3 * detail)                     # lit from above
    return np.dstack([lum, lum, lum, a])


def build_mist():
    return np.concatenate([mist_tile(P) for P in MISTS], axis=1)


# =====================================================================================================================
# Contact sheet
# =====================================================================================================================

def over_background(rgba, bg):
    a = rgba[..., 3:4]
    return rgba[..., :3] * a + np.asarray(bg)[None, None, :] * (1.0 - a)


def contact_sheet(images):
    """All atlases over a dark and a mid-grey background, stacked, width 2048."""
    W = 2048
    blocks = []
    for img in images:
        h, w, _ = img.shape
        step = int(math.ceil(w / (W // 2 - 16)))
        if step > 1:
            img = img[::step, ::step]
            h, w, _ = img.shape
        block = np.zeros((h + 16, W, 3))
        block[:] = 0.03
        block[8:8 + h, 8:8 + w] = over_background(img, (0.04, 0.045, 0.055))
        block[8:8 + h, W // 2 + 8:W // 2 + 8 + w] = over_background(img, (0.42, 0.43, 0.45))
        blocks.append(block)
    sheet = np.concatenate(blocks, axis=0)
    return np.dstack([sheet, np.ones(sheet.shape[:2])])




# =====================================================================================================================

def main():
    args = [a for a in sys.argv[1:] if a != '--']
    dist_only = '--dist' in args                     # only the nested distant-rain levels, nothing else rewritten
    args = [a for a in args if a != '--dist']
    styles = [a for a in args if a in STYLES] or list(STYLES)
    rest = [a for a in args if a not in STYLES]
    out = os.path.abspath(rest[0]) if rest else DEFAULT_OUT
    os.makedirs(out, exist_ok=True)
    if dist_only:
        for style in styles:
            d = os.path.join(out, style)
            os.makedirs(d, exist_ok=True)
            for name, img in zip(('rain_dist_d1', 'rain_dist_e2', 'rain_dist_e3'), build_dist_levels(style)):
                write_png(os.path.join(d, name + '.png'), img)
                print('wrote', style + '/' + name, img.shape[1], 'x', img.shape[0], flush=True)
        return
    mist = build_mist()
    write_png(os.path.join(out, 'rain_mist.png'), mist)
    print('wrote rain_mist')
    for style in styles:
        d = os.path.join(out, style)
        os.makedirs(d, exist_ok=True)
        built = []
        for name, fn in [('rain_streaks', build_streaks), ('rain_cards_mid', build_cards), ('rain_curtains_far', build_curtains),
                         ('rain_splashes', build_splashes), ('rain_patches', build_patches)]:
            img = fn(style)
            write_png(os.path.join(d, name + '.png'), img)
            built.append(img)
            print('wrote', style + '/' + name, img.shape[1], 'x', img.shape[0], flush=True)
        write_png(os.path.join(HERE, 'contact_sheet_' + style + '.png'), contact_sheet(built + [mist]))
    print('wrote contact sheets in', HERE)


if __name__ == '__main__':
    main()
