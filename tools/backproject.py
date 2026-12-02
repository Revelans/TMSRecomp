"""Back-projection: make an upscaled texture agree with its original.

    python tools/backproject.py <original.png> <upscaled.png> <out.png> [--iters 6]

AI upscalers invent sharp edges but drop fine grain (asphalt, concrete, scratches) and shift colours. The game only
ever had the original, so the upscale must shrink back to exactly that picture: each pass shrinks the result (area
average = what the GPU's mip / a far camera sees), takes the difference to the original, enlarges the difference
(bilinear: bicubic rang as halo lines along tile grout) and adds it. Sharp AI edges stay; the original's grain, colour and brightness come back. RGB only; alpha is
copied from <upscaled.png> when it has one.
"""
import argparse
import numpy as np
from PIL import Image


def backproject(orig, up, iters=6):
    """orig: HxWxC float array 0-255, up: (H*s)x(W*s)xC. Returns the corrected upscale."""
    h, w = orig.shape[:2]
    H, W = up.shape[:2]
    out = up.astype(np.float64)
    for _ in range(iters):
        down = np.stack([np.asarray(Image.fromarray(out[..., c].astype(np.float32), "F").resize((w, h), Image.BOX))
                         for c in range(out.shape[2])], -1)
        err = orig - down
        out += np.stack([np.asarray(Image.fromarray(err[..., c].astype(np.float32), "F").resize((W, H), Image.BILINEAR))
                         for c in range(err.shape[2])], -1)
        out = np.clip(out, 0, 255)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("orig")
    ap.add_argument("up")
    ap.add_argument("out")
    ap.add_argument("--iters", type=int, default=6)
    a = ap.parse_args()
    o = Image.open(a.orig).convert("RGBA")
    u = Image.open(a.up).convert("RGBA")
    rgb = backproject(np.asarray(o)[..., :3].astype(np.float64), np.asarray(u)[..., :3].astype(np.float64), a.iters)
    res = np.concatenate([np.round(rgb).astype(np.uint8), np.asarray(u)[..., 3:]], -1)
    Image.fromarray(res, "RGBA").save(a.out)


if __name__ == "__main__":
    # self-check: a back-projected upscale shrinks back to (almost exactly) the original
    rng = np.random.default_rng(1)
    o = rng.uniform(0, 255, (16, 16, 3))
    u = np.repeat(np.repeat(o, 4, 0), 4, 1) * 0.7 + 40  # wrong brightness on purpose
    b = backproject(o, u, 8)
    d = np.stack([np.asarray(Image.fromarray(b[..., c].astype(np.float32), "F").resize((16, 16), Image.BOX)) for c in range(3)], -1)
    assert np.abs(d - o).mean() < 2, np.abs(d - o).mean()
    main()
