"""Validate the on-device MAR definition against the teacher, on real clips.

The yawn threshold must be measured with the *same* landmark model and the same
index mapping the firmware will use. Calibrating on MediaPipe's 478 points and
applying the number to PFLD's 68 points would transfer a threshold across two
different geometries and silently mis-set it.

So this script runs the actual deployment model (`pfld68.onnx`, the fp32 source
of the shipped `.espdl`) on device-domain frames, computes MAR from iBUG points
48/54/62/66 exactly as `yawn.cpp` does, and compares it with the MediaPipe MAR
of the same frame.

Why the comparison is expected to agree: MAR is a ratio of two distances inside
the mouth. A crop box that is 10 % too large scales both numerator and
denominator equally, so the ratio survives box error, unlike a pixel distance.

    python -m tools.deploy.validate_mar --clips data/raw/self
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import cv2
import numpy as np

from tools.label import config as cfg
from tools.label import degrade, geometry, mouth, probe
from tools.label.face_teacher import FaceTeacher
from tools.label.frames import iter_frames
from tools.deploy import yawn_rule

ship_params = yawn_rule.YawnParams()

ROOT = Path(__file__).resolve().parents[2]
PFLD_ONNX = ROOT / "reference" / "prev-project" / "model" / "pfld68.onnx"
PFLD_SIZE = 112


def episodes(times: np.ndarray, values: np.ndarray, thr: float, min_dur: float) -> list[tuple[float, float, float]]:
    """Maximal stretches with value >= thr that last at least min_dur."""
    out: list[tuple[float, float, float]] = []
    start = None
    peak = 0.0
    for t, v in zip(times, values):
        if v >= thr:
            if start is None:
                start, peak = float(t), float(v)
            else:
                peak = max(peak, float(v))
        elif start is not None:
            if float(t) - start >= min_dur:
                out.append((start, float(t), peak))
            start = None
    if start is not None and float(times[-1]) - start >= min_dur:
        out.append((start, float(times[-1]), peak))
    return out


def face_box_from_landmarks(px: np.ndarray, w: int, h: int, margin: float = 0.10) -> list[int]:
    """Square detector-like box around the landmarks, as MSR/MNP would return."""
    x0, y0 = px.min(axis=0)
    x1, y1 = px.max(axis=0)
    cx, cy = (x0 + x1) / 2.0, (y0 + y1) / 2.0
    side = max(x1 - x0, y1 - y0) * (1.0 + margin)
    half = side / 2.0
    box = [
        int(max(0, round(cx - half))),
        int(max(0, round(cy - half))),
        int(min(w, round(cx + half))),
        int(min(h, round(cy + half))),
    ]
    return box


class Pfld:
    def __init__(self, path: Path):
        import onnxruntime as ort

        self.sess = ort.InferenceSession(str(path), providers=["CPUExecutionProvider"])
        self.name = self.sess.get_inputs()[0].name
        self.out_name = self.sess.get_outputs()[0].name

    def __call__(self, frame_bgr: np.ndarray, box: list[int]) -> np.ndarray:
        x0, y0, x1, y1 = box
        crop = frame_bgr[y0:y1, x0:x1]
        if crop.size == 0:
            return np.zeros((0, 2), np.float32)
        rgb = cv2.cvtColor(crop, cv2.COLOR_BGR2RGB)
        inp = cv2.resize(rgb, (PFLD_SIZE, PFLD_SIZE), interpolation=cv2.INTER_LINEAR)
        inp = (inp.astype(np.float32) / 255.0).transpose(2, 0, 1)[None]
        out = self.sess.run([self.out_name], {self.name: inp})[0].reshape(-1, 2)
        # Output is normalised to the crop box.
        pts = np.empty_like(out)
        pts[:, 0] = x0 + out[:, 0] * (x1 - x0)
        pts[:, 1] = y0 + out[:, 1] * (y1 - y0)
        return pts


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Compare PFLD-68 MAR with MediaPipe MAR")
    parser.add_argument("--clips", default=str(ROOT / "data" / "raw" / "self"))
    parser.add_argument("--pfld", default=str(PFLD_ONNX))
    parser.add_argument("--stride", type=int, default=5)
    parser.add_argument("--fit", choices=["auto", "none"], default="auto")
    parser.add_argument("--dump", default=None,
                        help="write landmark overlays here (image file) for the mapping check")
    args = parser.parse_args(argv)

    pfld = Pfld(Path(args.pfld))
    all_mp: list[float] = []
    all_pf: list[float] = []
    dumps: list[np.ndarray] = []

    for clip in sorted(Path(args.clips).glob("*.mp4")):
        fit = probe.probe_clip(clip, sample=60, verbose=False)
        if "error" in fit:
            print(f"{clip.name}: {fit['error']}")
            continue
        scale = float(fit["fit"]["scale"]) if args.fit == "auto" else 1.0

        mp_vals: list[float] = []
        pf_vals: list[float] = []
        times: list[float] = []
        with FaceTeacher(cfg.MODEL_PATH, video_mode=True) as teacher:
            for _idx, t_sec, frame in iter_frames(clip, args.stride):
                dev = degrade.simulate_device(frame, cfg.DEVICE_SIZE, cfg.DEFAULT_JPEG_Q, scale=scale)
                lm = teacher.detect(dev, int(t_sec * 1000))
                h, w = dev.shape[:2]
                if lm is None:
                    continue
                px = geometry.to_px(lm, w, h)
                if geometry.iod_px(px) < cfg.MIN_IOD_PX:
                    continue
                mp = mouth.mar_mediapipe(px)
                box = face_box_from_landmarks(px, w, h)
                pts = pfld(dev, box)
                if len(pts) < 68:
                    continue
                pf = mouth.mar_ibug(pts)
                mp_vals.append(mp)
                pf_vals.append(pf)
                times.append(t_sec)
                if args.dump and (mp > 0.35 or mp < 0.03) and len(dumps) < 12:
                    vis = dev.copy()
                    for i in range(68):
                        x, y = int(round(pts[i, 0])), int(round(pts[i, 1]))
                        colour = (0, 0, 255) if i in (48, 54, 62, 66) else (0, 255, 0)
                        cv2.circle(vis, (x, y), 1, colour, -1)
                    cv2.putText(vis, f"PFLD MAR {pf:.2f} / MP {mp:.2f}", (8, 24),
                                cv2.FONT_HERSHEY_SIMPLEX, 0.6, (255, 255, 0), 2)
                    dumps.append(cv2.resize(vis[box[1]:box[3], box[0]:box[2]], (256, 256)))

        if not pf_vals:
            print(f"{clip.name}: no usable frames")
            continue
        mp_a, pf_a = np.asarray(mp_vals), np.asarray(pf_vals)
        t_a = np.asarray(times)
        print(f"\n=== {clip.name} ===")
        print(f"  frames {len(pf_a)}")
        for tag, v in (("MediaPipe", mp_a), ("PFLD-68  ", pf_a)):
            print(f"  {tag} MAR  p05={np.percentile(v, 5):.3f} p50={np.percentile(v, 50):.3f}"
                  f" p90={np.percentile(v, 90):.3f} p99={np.percentile(v, 99):.3f} max={v.max():.3f}")
        print(f"  pearson r = {np.corrcoef(mp_a, pf_a)[0, 1]:+.3f}")

        # MediaPipe is the reference: a closed mouth is MAR < 0.10, a yawn is
        # MAR >= 0.35. How far apart are the PFLD values of those two sets?
        closed = pf_a[mp_a < 0.10]
        opened = pf_a[mp_a >= 0.35]
        print(f"  PFLD on closed-reference frames (n={len(closed)}): "
              f"p50={np.percentile(closed, 50):.3f} p99={np.percentile(closed, 99):.3f}"
              f" max={closed.max():.3f}")
        if len(opened):
            print(f"  PFLD on open-reference frames  (n={len(opened)}): "
                  f"min={opened.min():.3f} p10={np.percentile(opened, 10):.3f}"
                  f" p50={np.percentile(opened, 50):.3f}")
        for thr in (0.18, 0.20, 0.22, 0.25, 0.30):
            fp = float(np.mean(closed >= thr) * 100)
            fn = float(np.mean(opened < thr) * 100) if len(opened) else float("nan")
            print(f"    thr {thr:.2f}: closed frames over thr {fp:5.2f} %"
                  f"   open frames under thr {fn:5.2f} %")

        # Episode view: what a plain threshold would fire on.
        ref = episodes(t_a, mp_a, 0.30, 0.6)
        print(f"  MediaPipe reference episodes >= 0.6 s: {len(ref)}")
        for thr in (0.18, 0.20, 0.22, 0.25, 0.30):
            got = episodes(t_a, pf_a, thr, 0.6)
            hit = sum(1 for e in ref if any(not (g[1] < e[0] - 1.0 or g[0] > e[1] + 1.0) for g in got))
            extra = len(got) - hit
            print(f"    PFLD thr {thr:.2f}: {len(got)} episodes, {hit}/{len(ref)} reference events,"
                  f" {extra} unmatched")

        # The rule that actually ships: hysteresis, 800 ms, 2 s refractory,
        # stale timeout. Same code path the firmware uses (mirrored).
        t_ms = [int(round(x * 1000.0)) for x in times]
        ship = yawn_rule.replay(t_ms, [float(v) for v in pf_vals])
        ref_ship = yawn_rule.replay(t_ms, [float(v) for v in mp_vals])
        matched = sum(1 for r in ref_ship.yawns
                      if any(abs(y.counted_ms - r.counted_ms) <= 2000 for y in ship.yawns))
        print(f"  shipping rule (enter {ship_params.mar_enter:.2f} / exit "
              f"{ship_params.mar_exit:.2f} / {ship_params.min_ms} ms):")
        print(f"    MediaPipe reference {len(ref_ship.yawns)} yawns, PFLD {len(ship.yawns)} yawns,"
              f" {matched}/{len(ref_ship.yawns)} matched, {len(ship.yawns) - matched} unmatched")
        for y in ship.yawns:
            print(f"      yawn at {y.counted_ms / 1000.0:6.2f} s  peak MAR {y.peak:.3f}"
                  f"  open {y.duration_ms / 1000.0:4.2f} s"
                  f"{'  (landmarks lost)' if y.lost else ''}")

        all_mp.extend(mp_a.tolist())
        all_pf.extend(pf_a.tolist())

    if all_mp:
        a, b = np.asarray(all_mp), np.asarray(all_pf)
        print(f"\nALL CLIPS: n={len(a)}  r={np.corrcoef(a, b)[0, 1]:+.3f}")
        # Agreement of a threshold decision is what actually matters.
        for thr in (0.18, 0.20, 0.22, 0.25, 0.30):
            agree = np.mean((a >= thr) == (b >= thr)) * 100
            print(f"  threshold {thr:.2f}: decision agreement {agree:.2f} %"
                  f"  (mediapipe open {np.mean(a >= thr) * 100:.1f} %, pfld open {np.mean(b >= thr) * 100:.1f} %)")

    if args.dump and dumps:
        while len(dumps) % 4:
            dumps.append(np.zeros_like(dumps[0]))
        rows = [np.hstack(dumps[i:i + 4]) for i in range(0, len(dumps), 4)]
        out = Path(args.dump)
        cv2.imwrite(str(out), np.vstack(rows), [int(cv2.IMWRITE_JPEG_QUALITY), 92])
        print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
