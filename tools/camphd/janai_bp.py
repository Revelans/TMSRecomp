"""janai_bp.py <model.onnx> <lo dir> <hi dir> [W H]: 4K movie frames with AnimeJaNai + back-projection (s133 pilot on m07).

Every lo/NNNN.png (the game's 1280x720 frame) -> AnimeJaNai 2x (ONNX, DirectML GPU) -> Lanczos to W x H (default
3840x2160) -> tools/backproject.py against the original frame (6 passes) -> hi/NNNN.png. Why: the old movies
(realesr-animevideov3, no back-projection) turned the artists' out-of-focus backgrounds into hard cartoon shapes and
shimmered (pilot flower clip: extra frame-to-frame change 7.75 vs 3.66 with this). Back-projection runs in a process pool
while the GPU does the next frames. Needs onnxruntime-directml, numpy, pillow (Python 3.12 venv). Frames already in hi
are kept (resumable)."""
import os
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from backproject import backproject  # noqa: E402


def finish(lo_path, up, out_path, size):
    """Lanczos the 2x frame to the target size, back-project to the original, save."""
    orig = np.asarray(Image.open(lo_path).convert("RGB"), np.float64)
    u = Image.fromarray(up).resize(size, Image.LANCZOS)
    out = backproject(orig, np.asarray(u, np.float64))
    Image.fromarray((out + 0.5).astype(np.uint8)).save(out_path + ".tmp.png")
    os.replace(out_path + ".tmp.png", out_path)


def main(model, lo, hi, w=3840, h=2160):
    import onnxruntime as ort
    s = ort.InferenceSession(model, providers=["DmlExecutionProvider", "CPUExecutionProvider"])
    inp = s.get_inputs()[0]
    dt = np.float16 if "float16" in inp.type else np.float32
    os.makedirs(hi, exist_ok=True)
    todo = [f for f in sorted(os.listdir(lo)) if f.endswith(".png") and not os.path.exists(os.path.join(hi, f))]
    with ProcessPoolExecutor(max(1, (os.cpu_count() or 4) - 2)) as pool:
        jobs = []
        for f in todo:
            a = np.asarray(Image.open(os.path.join(lo, f)).convert("RGB"), np.float32) / 255
            y = s.run(None, {inp.name: a.transpose(2, 0, 1)[None].astype(dt)})[0][0]
            up = (np.clip(y.astype(np.float32).transpose(1, 2, 0), 0, 1) * 255 + 0.5).astype(np.uint8)
            jobs.append(pool.submit(finish, os.path.join(lo, f), up, os.path.join(hi, f), (int(w), int(h))))
            if len(jobs) > 64:  # keep memory bounded (a 2x frame is 11 MB)
                jobs.pop(0).result()
        for j in jobs:
            j.result()


if __name__ == "__main__":
    main(*sys.argv[1:6])
