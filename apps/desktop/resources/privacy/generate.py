#!/usr/bin/env python3
"""Generate the original privacy-screen presets shipped with CrossDesk.

These procedurally drawn images are original works created for CrossDesk and
released under the same license as the project. No third-party artwork is used.
Requires Pillow and NumPy; deterministic for a given Pillow/NumPy version.
"""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

W, H = 1920, 1080
OUT = Path(__file__).resolve().parent


def save(name: str, rgb: np.ndarray) -> None:
    image = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), "RGB")
    image.save(OUT / name, "JPEG", quality=87, optimize=True, progressive=True)
    print(name, (OUT / name).stat().st_size)


def blank() -> tuple[np.ndarray, np.ndarray]:
    y = np.linspace(0.0, 1.0, H, dtype=np.float32)[:, None]
    x = np.linspace(0.0, 1.0, W, dtype=np.float32)[None, :]
    return np.broadcast_to(x, (H, W)).copy(), np.broadcast_to(y, (H, W)).copy()


def gradient(stops: list[tuple[float, tuple[int, int, int]]], v: np.ndarray) -> np.ndarray:
    out = np.zeros(v.shape + (3,), dtype=np.float32)
    for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
        t = np.clip((v - p0) / max(p1 - p0, 1e-6), 0.0, 1.0)[..., None]
        t = t * t * (3.0 - 2.0 * t)
        mask = (v >= p0) & (v <= p1)
        seg = np.array(c0, dtype=np.float32) * (1.0 - t) + np.array(c1, dtype=np.float32) * t
        out = np.where(mask[..., None], seg, out)
    return out


def add_glow(rgb: np.ndarray, cx: float, cy: float, rx: float, ry: float,
             color: tuple[int, int, int], strength: float) -> None:
    x, y = blank()
    d = ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2
    glow = np.exp(-d * 2.2) * strength
    rgb += glow[..., None] * np.array(color, dtype=np.float32)


def stars(rgb: np.ndarray, rng: np.random.Generator, count: int, max_y: float = 0.75,
          bright: float = 1.0) -> None:
    layer = np.zeros((H, W), dtype=np.float32)
    xs = rng.integers(0, W, count)
    ys = (rng.random(count) ** 1.5 * H * max_y).astype(int)
    mag = rng.random(count) ** 3.5
    for x, y, m in zip(xs, ys, mag):
        layer[y, x] = max(layer[y, x], (0.35 + 0.65 * m) * bright)
        if m > 0.55:
            for dx, dy, k in ((1, 0, 0.35), (-1, 0, 0.35), (0, 1, 0.35), (0, -1, 0.35)):
                if 0 <= y + dy < H and 0 <= x + dx < W:
                    layer[y + dy, x + dx] = max(layer[y + dy, x + dx], m * k * bright)
    blurred = np.asarray(Image.fromarray((layer * 255).astype(np.uint8)).filter(
        ImageFilter.GaussianBlur(0.7)), dtype=np.float32) / 255.0
    rgb += (layer * 0.9 + blurred * 0.7)[..., None] * np.array([230, 238, 255], dtype=np.float32)


def ridge(x: np.ndarray, base: float, terms: list[tuple[float, float, float]]) -> np.ndarray:
    y = np.full_like(x, base, dtype=np.float32)
    for amp, freq, phase in terms:
        y += amp * np.sin(x * freq * 2 * np.pi + phase)
    return y


def finish(rgb: np.ndarray, rng: np.random.Generator, vignette: float = 0.28) -> np.ndarray:
    x, y = blank()
    r2 = ((x - 0.5) * 1.35) ** 2 + ((y - 0.5) * 1.1) ** 2
    rgb *= (1.0 - vignette * np.clip(r2, 0.0, 1.0))[..., None]
    grain = rng.normal(0.0, 1.7, (H, W, 1)).astype(np.float32)
    rgb += grain
    return rgb


def aurora() -> np.ndarray:
    rng = np.random.default_rng(1171)
    x, y = blank()
    rgb = gradient([
        (0.00, (3, 6, 22)),
        (0.35, (8, 22, 52)),
        (0.68, (12, 52, 74)),
        (0.84, (20, 78, 88)),
        (1.00, (8, 24, 44)),
    ], y)
    stars(rgb, rng, 1900, max_y=0.72)
    # Two layered aurora curtains: tall smooth ribbons with soft vertical rays.
    ribbons = Image.new("RGB", (W, H), (0, 0, 0))
    rd = ImageDraw.Draw(ribbons, "RGBA")
    for layer_i, (base, amp, phase, colors) in enumerate([
        (300, 95, 0.6, [(60, 255, 180), (40, 170, 255)]),
        (410, 70, 2.1, [(150, 90, 255), (40, 220, 210)]),
    ]):
        for step in range(0, W, 3):
            t = x[0, step]
            curve = base + amp * np.sin(t * 0.008 + phase) + 35 * np.sin(t * 0.021 + phase * 2)
            height = (150 + 90 * np.sin(t * 0.012 + phase + 1.2) + 55 * np.sin(t * 0.034 + 0.4)) * (0.55 + 0.45 * layer_i)
            c0, c1 = colors
            for k in range(9):
                frac = k / 8.0
                ray = 0.62 + 0.38 * max(0.0, float(np.sin(t * 0.16 + phase * 3.0)))
                alpha = int((1.0 - frac) ** 1.6 * 44 * ray)
                col = tuple(int(c0[j] * (1 - frac * 0.55) + c1[j] * frac * 0.55) for j in range(3)) + (alpha,)
                y0 = int(curve - height * 0.35 + frac * height)
                rd.line([(step, y0), (step, y0 + int(height / 9) + 6)], fill=col, width=4)
    ribbons = ribbons.filter(ImageFilter.GaussianBlur(10))
    glow = np.asarray(ribbons.filter(ImageFilter.GaussianBlur(38)), dtype=np.float32)
    rgb += np.asarray(ribbons, dtype=np.float32) * 0.6 + glow * 0.55
    # Distant mountain ridge and its reflection in the lake.
    horizon = 790
    xs = np.arange(W, dtype=np.float32) / W
    ridge_far = ridge(xs, 700, [(42, 1.7, 0.4), (24, 4.3, 1.2), (12, 9.0, 2.2)])
    near = ridge(xs, 760, [(46, 2.6, 2.0), (20, 6.1, 0.4), (9, 13.0, 1.0)])
    for yy in range(600, horizon):
        pass
    for row in range(int(ridge_far.min()) - 2, horizon):
        pass
    for xx in range(W):
        top = int(ridge_far[xx])
        near_top = int(near[xx])
        rgb[top:horizon, xx] = np.array([9, 20, 38], dtype=np.float32)
        rgb[near_top:horizon, xx] = np.array([5, 12, 24], dtype=np.float32)
    # Lake: mirrored sky tint with soft ripple highlights.
    lake = gradient([(0.0, (6, 20, 38)), (0.2, (10, 40, 58)), (1.0, (3, 10, 22))],
                    np.clip((y - horizon / H) / (1 - horizon / H), 0, 1))[horizon:, :, :]
    rgb[horizon:, :, :] = lake * 0.9
    xs2 = np.linspace(0, 1, W, dtype=np.float32)[None, :]
    yy2 = np.linspace(0, 1, H - horizon, dtype=np.float32)[:, None]
    ripple = np.sin((yy2 * 130 + 7.0 * np.sin(xs2 * 31 + yy2 * 10))) * 0.5 + 0.5
    shimmer = np.exp(-((xs2 - 0.55) / 0.30) ** 2) * ripple * 0.42 * (1.0 - yy2 * 0.45)
    rgb[horizon:] += shimmer[..., None] * np.array([70, 190, 185], dtype=np.float32)
    return finish(rgb, rng, 0.3)


def dunes() -> np.ndarray:
    rng = np.random.default_rng(1172)
    x, y = blank()
    rgb = gradient([
        (0.00, (35, 28, 74)),
        (0.24, (105, 54, 104)),
        (0.46, (224, 108, 104)),
        (0.62, (250, 168, 102)),
        (0.72, (255, 214, 150)),
        (1.00, (120, 62, 60)),
    ], y)
    # Sun and broad warm haze.
    cx, cy = 0.68, 0.58
    add_glow(rgb, cx, cy, 0.34, 0.42, (255, 178, 96), 0.55)
    d = np.sqrt(((x - cx) * 1.0) ** 2 + ((y - cy) * (H / W)) ** 2)
    rgb = np.where((d < 0.088)[..., None], np.array([255, 236, 190], dtype=np.float32), rgb)
    add_glow(rgb, cx, cy, 0.12, 0.12, (255, 220, 160), 0.7)
    stars(rgb, rng, 300, max_y=0.28, bright=0.5)
    # Thin cloud bands.
    for band in range(7):
        by = 0.22 + band * 0.045 + 0.02 * rng.random()
        bx = rng.uniform(0.1, 0.9)
        bw = rng.uniform(0.25, 0.55)
        band_mask = np.exp(-((y - by) / 0.012) ** 2) * np.exp(-((x - bx) / bw) ** 2)
        rgb += band_mask[..., None] * np.array([40, 24, 30], dtype=np.float32)
    xs = np.linspace(0, 1, W, dtype=np.float32)
    for idx, (base, terms, light, dark) in enumerate([
        (0.66, [(0.035, 1.2, 0.4), (0.015, 3.2, 1.7)], (238, 152, 118), (150, 78, 86)),
        (0.76, [(0.05, 1.0, 2.4), (0.02, 2.9, 0.3)], (214, 118, 92), (112, 52, 66)),
        (0.88, [(0.045, 0.8, 4.0), (0.022, 2.2, 1.1)], (168, 82, 74), (72, 34, 48)),
    ]):
        curve = ridge(xs, base, terms)
        for xx in range(W):
            top = int(curve[xx] * H)
            if top >= H:
                continue
            rows = np.arange(top, H)
            t = (rows - top) / max(1.0, H - top)
            # Lit crest fading into the shadowed lee of each dune.
            slope = np.gradient(curve)[xx]
            lit = np.clip(0.55 + slope * 9.0 + 0.25 * np.sin(xx * 0.01 + idx), 0.0, 1.0)
            col = (np.array(light) * (1 - t[:, None] * 0.5) * lit +
                   np.array(dark) * (0.45 + t[:, None] * 0.55) * (1 - lit))
            rgb[top:, xx] = col
        # Soft crest highlight.
        crest = np.exp(-((y - curve[None, :]) / 0.006) ** 2)
        rgb += crest[..., None] * np.array([38, 22, 16], dtype=np.float32)
    return finish(rgb, rng, 0.25)


def tide() -> np.ndarray:
    rng = np.random.default_rng(1173)
    x, y = blank()
    horizon = 0.66
    rgb = gradient([
        (0.00, (4, 8, 28)),
        (0.28, (9, 22, 58)),
        (0.55, (18, 48, 86)),
        (horizon, (48, 96, 122)),
        (1.00, (4, 14, 32)),
    ], y)
    stars(rgb, rng, 1500, max_y=0.6)
    cx, cy = 0.62, 0.36
    add_glow(rgb, cx, cy, 0.24, 0.3, (120, 160, 220), 0.45)
    d = np.sqrt(((x - cx) * 1.0) ** 2 + ((y - cy) * (H / W)) ** 2)
    craters = 0.035 * np.sin((x - cx) * 160) * np.cos((y - cy) * 150)
    moon_mask = d < 0.082
    moon_col = np.array([228, 236, 248], dtype=np.float32) + craters[..., None] * 18.0
    rgb = np.where(moon_mask[..., None], moon_col, rgb)
    # Sea surface with perspective-compressed wave bands under the moon.
    sea_start = int(horizon * H)
    yy = np.linspace(0, 1, H - sea_start, dtype=np.float32)[:, None]
    xx = np.linspace(0, 1, W, dtype=np.float32)[None, :]
    sea = gradient([(0.0, (34, 78, 108)), (0.25, (14, 42, 74)), (1.0, (3, 12, 30))],
                   np.broadcast_to(np.clip(horizon + yy * (1 - horizon), 0, 1),
                                   (H - sea_start, W)).copy())
    bands = np.sin(yy * (250.0 + 120.0 * yy) + np.sin(xx * 17 + yy * 8) * 2.2)
    bands = np.clip(bands, 0, 1) ** 6
    column = np.exp(-((xx - cx) / (0.04 + 0.24 * yy)) ** 2)
    shimmer = bands * column * (0.25 + 0.75 * (1 - yy)) * 1.35
    sea += shimmer[..., None] * np.array([150, 190, 225], dtype=np.float32)
    # Small ambient wave glints across the width.
    glints = np.clip(np.sin(yy * 190 + np.sin(xx * 11) * 1.5), 0, 1) ** 12
    sea += glints[..., None] * (1 - yy[..., None]) * np.array([6, 15, 24], dtype=np.float32)
    rgb[sea_start:, :, :] = sea
    return finish(rgb, rng, 0.3)


def forest() -> np.ndarray:
    rng = np.random.default_rng(1174)
    x, y = blank()
    rgb = gradient([
        (0.00, (196, 220, 222)),
        (0.28, (228, 236, 222)),
        (0.52, (246, 226, 186)),
        (1.00, (86, 118, 110)),
    ], y)
    add_glow(rgb, 0.7, 0.36, 0.32, 0.34, (255, 226, 170), 0.75)
    add_glow(rgb, 0.7, 0.36, 0.075, 0.075, (255, 245, 214), 1.0)
    xs = np.linspace(0, 1, W, dtype=np.float32)
    layers = [
        (0.52, [(0.05, 1.1, 0.5), (0.02, 3.4, 1.4)], (122, 158, 150), 0.55),
        (0.60, [(0.055, 1.4, 2.2), (0.025, 3.9, 0.7)], (86, 128, 120), 0.72),
        (0.69, [(0.06, 1.0, 4.0), (0.03, 2.8, 1.9)], (56, 96, 90), 0.86),
        (0.79, [(0.055, 1.25, 1.1), (0.028, 4.2, 2.7)], (30, 64, 62), 1.0),
    ]
    for base, terms, color, strength in layers:
        curve = ridge(xs, base, terms)
        for xx in range(W):
            top = int(curve[xx] * H)
            if top >= H:
                continue
            rows = np.arange(top, H)
            t = (rows - top) / max(1.0, H - top)
            col = np.array(color, dtype=np.float32) * (0.74 + 0.26 * (1 - t[:, None])) * strength + \
                  np.array([235, 225, 195], dtype=np.float32) * (1 - strength) * 0.55
            rgb[top:, xx] = col
        # Mist layers between ridges.
        rgb += np.exp(-((y - curve[None, :] - 0.018) / 0.02) ** 2)[..., None] * np.array([28, 34, 30], dtype=np.float32)
    # Authentic pine silhouettes on the nearest ridge.
    curve = ridge(xs, 0.80, [(0.05, 1.25, 1.1), (0.028, 4.2, 2.7)])
    draw_img = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8))
    draw = ImageDraw.Draw(draw_img, "RGBA")
    for _ in range(120):
        tx = int(rng.uniform(0, W))
        ground = int(curve[tx] * H) + rng.integers(-8, 18)
        height = int(rng.uniform(55, 150))
        width = max(10, int(height * rng.uniform(0.24, 0.36)))
        base_col = (15, 38, 38)
        for tier in range(5):
            frac = tier / 5.0
            y_top = ground - int(height * (1 - frac * 0.78))
            y_bottom = ground - int(height * (0.55 - frac * 0.55))
            half = int(width * (0.28 + frac * 0.72) / 2)
            alpha = int(185 + 50 * (1 - frac))
            draw.polygon([(tx, y_top), (tx - half, y_bottom), (tx + half, y_bottom)],
                         fill=base_col + (alpha,))
        draw.rectangle([tx - 2, ground - 8, tx + 2, ground + 6], fill=(12, 28, 28, 220))
    rgb = np.asarray(draw_img.filter(ImageFilter.GaussianBlur(0.5)), dtype=np.float32)
    # Very light cream mist in the foreground valley.
    rgb += np.exp(-((y - 0.9) / 0.09) ** 2)[..., None] * np.array([30, 32, 26], dtype=np.float32)
    return finish(rgb, rng, 0.22)


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    save("aurora.jpg", aurora())
    save("dunes.jpg", dunes())
    save("tide.jpg", tide())
    save("forest.jpg", forest())
