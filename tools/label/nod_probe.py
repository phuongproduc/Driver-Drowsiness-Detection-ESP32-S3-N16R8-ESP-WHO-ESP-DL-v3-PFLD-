"""Measure the head-nod signal on recorded clips, in the device domain.

Why this exists
---------------
The 15 Hz path has only the 5 keypoints from MSR+MNP, so a head-down signal has
to come from two *normalised 2D distances* that fall out of the same points the
eye crops already need (`firmware/main/geometry.hpp`):

    nose_mouth = (mouth_y - nose_y) / IOD      shrinks when the head tips down
    eye_nose   = (nose_y - eye_mid_y) / IOD    grows when the head tips down

Both are divided by IOD, so they are invariant to distance from the lens - a
driver leaning back must not look like a nod.

The question this script answers is **how far apart are upright and head-down on
those two numbers, on real frames?** Reading a threshold off the gap, rather
than picking one, is the same method that set `MAR >= 0.20` for yawns
(docs/results.md §8).

Ground truth is MediaPipe's facial transformation matrix - a 3D pose fitted to
the same degraded frame - not a hand label. One trap is worth recording: the
pitch axis is `atan2(R[2][1], R[2][2])`, and an earlier version of this file
used `atan2(-R[2][0], ...)`, which is yaw. That produced a table of weak
correlations that looked like a real negative result.
`tools/deploy/mp_axis_sign.py` settles the axis by applying a known rotation;
`tools/label/nod_proxy_separation.py` then measures the separation properly.

What the measurement found (docs/results.md §8.7): the ratios separate a
*sustained* 15 degree head-down perfectly, and an open mouth moves them the other
way, so a yawn is not a false nod. But the recorded episodes are 4-6 s of
posture, not the 0.5-2 s dip of a real nod, so no duration rule is calibrated
here.

Usage
-----
    python -m tools.label.nod_probe data/raw/self/face_1.mp4
    python -m tools.label.nod_probe data/raw/self --csv data/raw/self/nod.csv
    python -m tools.label.nod_probe --from-csv data/raw/self/nod.csv --json ...

The CSV is per-frame and is what the threshold table is derived from; it is kept
next to the clips so the numbers in the report can be re-checked without
re-running MediaPipe. `--from-csv` rebuilds the summary from it, because the
summary is a pure function of those rows.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import statistics
import sys
from pathlib import Path

import cv2
import numpy as np

from . import config as cfg
from . import degrade, geometry
from .face_teacher import FaceTeacher
from .frames import iter_frames, video_info

#: MediaPipe FaceMesh points used as the 5-point stand-in. The firmware's MSR
#: gives eye centres, nose tip and a mouth point; the teacher equivalent is the
#: eye contour centres, landmark 1, and the mouth-corner midpoint.


def _pct(values: list[float], q: float) -> float:
    if not values:
        return float("nan")
    return float(np.percentile(np.asarray(values, dtype=np.float64), q))


def _euler_pitch(matrix: np.ndarray) -> tuple[float, float, float]:
    """Pitch/yaw/roll in degrees from a 4x4 transform.

    The matrix is canonical-face -> camera, so the rotation block is what a
    head-pose node would report. For R = Rz*Ry*Rx the x-axis angle is
    ``atan2(R[2][1], R[2][2])``; that is the nod axis, and which physical axis
    it is was settled by experiment rather than by assuming a convention:
    warping a frame by a 15 degree rotation about the camera x axis moves this
    column and leaves ``atan2(-R[2][0])`` alone (tools/deploy/mp_axis_sign.py).
    Positive = chin towards the chest, the same convention as `pnp.hpp`.
    ``atan2`` with the hypot form is used for yaw because ``asin`` loses
    precision near 90 degrees.
    """
    r = np.asarray(matrix, dtype=np.float64)[:3, :3]
    pitch = math.degrees(math.atan2(r[2, 1], r[2, 2]))
    yaw = math.degrees(math.atan2(-r[2, 0], math.hypot(r[2, 1], r[2, 2])))
    roll = math.degrees(math.atan2(r[1, 0], r[0, 0]))
    return pitch, yaw, roll


def _proxies(px: np.ndarray) -> dict[str, float]:
    """The two firmware distances, plus the ratio `probe.py` prints."""
    e0, e1 = geometry.eye_centres(px)
    eye_mid = (e0 + e1) / 2.0
    iod = float(np.linalg.norm(e0 - e1))
    if iod < 1e-6:
        return {}
    nose = px[geometry.NOSE_TIP]
    mouth = (px[geometry.MOUTH_LEFT] + px[geometry.MOUTH_RIGHT]) / 2.0
    eye_nose = float(nose[1] - eye_mid[1]) / iod
    nose_mouth = float(mouth[1] - nose[1]) / iod
    return {
        "iod": iod,
        "eye_nose": eye_nose,
        "nose_mouth": nose_mouth,
        # The whole eye->mouth vertical, normalised by IOD. This is the one that
        # should actually move when the head tips: a rotation foreshortens the
        # face, and the *ratio* of the two halves barely changes because both
        # shrink together.
        "eye_mouth": eye_nose + nose_mouth,
        "ratio": eye_nose / nose_mouth if nose_mouth > 1e-6 else float("nan"),
    }


def _scale_for_clip(path: Path, sample: int = 40) -> tuple[float, dict]:
    """Median native IOD -> the same per-clip uniform scale `probe.py` uses."""
    info = video_info(path)
    stride = max(1, int(round(info["frames"] / max(1, sample)))) if info["frames"] else 1
    iods: list[float] = []
    with FaceTeacher(cfg.MODEL_PATH, video_mode=True) as teacher:
        for _idx, t_sec, frame in iter_frames(path, stride):
            landmarks = teacher.detect(frame, int(t_sec * 1000))
            if landmarks is None:
                continue
            h, w = frame.shape[:2]
            px = geometry.to_px(landmarks, w, h)
            iod = geometry.iod_px(px)
            if iod >= cfg.MIN_IOD_PX:
                iods.append(iod)
    if not iods:
        raise RuntimeError(f"{path}: no usable face at native resolution")
    median = statistics.median(iods)
    return degrade.scale_for_iod(median, cfg.DEVICE_IOD_PX), {
        "median_iod_native_px": round(median, 2),
        "scale": round(degrade.scale_for_iod(median, cfg.DEVICE_IOD_PX), 5),
        "samples": len(iods),
        **info,
    }


def measure_clip(
    path: Path,
    stride: int = 3,
    limit: int = 0,
    jpeg_q: int = cfg.DEFAULT_JPEG_Q,
    device_size: tuple[int, int] = cfg.DEVICE_SIZE,
) -> tuple[list[dict], dict]:
    scale, meta = _scale_for_clip(path)
    rows: list[dict] = []
    seen = 0
    with FaceTeacher(cfg.MODEL_PATH, video_mode=True, with_transform=True) as teacher:
        for _idx, t_sec, frame in iter_frames(path, stride):
            seen += 1
            if limit and seen > limit:
                break
            dev = degrade.simulate_device(
                frame, size=device_size, jpeg_q=jpeg_q, scale=scale
            )
            landmarks = teacher.detect(dev, int(round(t_sec * 1000)))
            if landmarks is None or teacher.last_transform is None:
                continue
            h, w = dev.shape[:2]
            px = geometry.to_px(landmarks, w, h)
            if geometry.iod_px(px) < cfg.MIN_IOD_PX:
                continue
            pitch, yaw, roll = _euler_pitch(teacher.last_transform)
            prow = _proxies(px)
            if not prow:
                continue
            rows.append(
                {
                    "t_s": round(float(t_sec), 3),
                    "pitch": round(pitch, 3),
                    "yaw": round(yaw, 3),
                    "roll": round(roll, 3),
                    **{k: round(v, 4) for k, v in prow.items()},
                }
            )
    return rows, meta


def _corr(a: list[float], b: list[float]) -> float:
    if len(a) < 3:
        return float("nan")
    x = np.asarray(a, dtype=np.float64)
    y = np.asarray(b, dtype=np.float64)
    if x.std() < 1e-9 or y.std() < 1e-9:
        return float("nan")
    return float(np.corrcoef(x, y)[0, 1])


def _episodes(times: list[float], flags: list[bool], min_ms: int) -> list[tuple[float, float]]:
    out: list[tuple[float, float]] = []
    start = None
    last = None
    for t, f in zip(times, flags):
        if f:
            start = t if start is None else start
            last = t
        elif start is not None:
            if (last - start) * 1000.0 >= min_ms:
                out.append((start, last))
            start = None
    if start is not None and (last - start) * 1000.0 >= min_ms:
        out.append((start, last))
    return out


def summarise(rows: list[dict], min_ms: int = 300) -> dict:
    """Correlate the device proxies with the teacher, then look for a gap."""
    if not rows:
        return {"error": "no usable frames"}
    times = [r["t_s"] for r in rows]
    pitch = [r["pitch"] for r in rows]
    # A clip is mostly upright, so the median is the neutral head pose. Using a
    # relative pitch is what makes the number comparable between a phone held
    # high and one held low; the device would learn the same baseline online.
    base = statistics.median(pitch)
    pitch_rel = [p - base for p in pitch]

    corr = {
        "pitch_vs_nose_mouth": _corr(pitch_rel, [r["nose_mouth"] for r in rows]),
        "pitch_vs_eye_nose": _corr(pitch_rel, [r["eye_nose"] for r in rows]),
        "pitch_vs_eye_mouth": _corr(pitch_rel, [r["eye_mouth"] for r in rows]),
        "pitch_vs_ratio": _corr(pitch_rel, [r["ratio"] for r in rows]),
        "pitch_vs_yaw": _corr(pitch_rel, [r["yaw"] for r in rows]),
    }

    # Which sign is "down"? Not inferred from the data any more: the nod axis
    # was identified by applying a known rotation and watching which Euler
    # column moved (tools/deploy/mp_axis_sign.py), and a positive angle is a
    # nod forward by construction. A data-dependent guess here could silently
    # invert the rule for one clip.
    down = pitch_rel

    table = []
    upright_idx = [i for i, d in enumerate(down) if d < 3.0]
    for thr in (5.0, 8.0, 10.0, 12.0, 15.0, 20.0):
        flags = [d >= thr for d in down]
        nod_idx = [i for i, f in enumerate(flags) if f]
        eps = _episodes(times, flags, min_ms)
        row = {
            "threshold_deg": thr,
            "frames": len(nod_idx),
            "episodes": len(eps),
            "longest_s": round(max((b - a for a, b in eps), default=0.0), 2),
        }
        for key in ("nose_mouth", "eye_nose", "ratio"):
            up = [rows[i][key] for i in upright_idx]
            nd = [rows[i][key] for i in nod_idx]
            row[key + "_upright"] = (
                (round(_pct(up, 5), 3), round(_pct(up, 50), 3), round(_pct(up, 95), 3))
                if up else None
            )
            row[key + "_nod"] = (
                (round(_pct(nd, 5), 3), round(_pct(nd, 50), 3), round(_pct(nd, 95), 3))
                if nd else None
            )
        table.append(row)

    return {
        "frames": len(rows),
        "seconds": round(times[-1] - times[0], 2),
        "pitch_baseline_deg": round(base, 2),
        "pitch_range_deg": (round(min(pitch), 1), round(max(pitch), 1)),
        "down_sign": "pitch increases when nodding (positive = chin towards the chest)",
        "corr": {k: round(v, 3) for k, v in corr.items()},
        "table": table,
    }


def print_summary(path: Path, meta: dict, summary: dict) -> None:
    print(f"\n=== {path.name} ===")
    if meta:
        print(f"  device fit   scale {meta['scale']}  (native IOD {meta['median_iod_native_px']} px)")
    if "error" in summary:
        print(f"  {summary['error']}")
        return
    print(f"  frames       {summary['frames']} over {summary['seconds']} s")
    print(f"  teacher pitch {summary['pitch_range_deg'][0]} .. {summary['pitch_range_deg'][1]} deg"
          f", baseline {summary['pitch_baseline_deg']} ({summary['down_sign']})")
    c = summary["corr"]
    print(f"  correlation  pitch~nose_mouth {c['pitch_vs_nose_mouth']:+.2f}"
          f"  pitch~eye_nose {c['pitch_vs_eye_nose']:+.2f}"
          f"  pitch~ratio {c['pitch_vs_ratio']:+.2f}"
          f"  pitch~yaw {c['pitch_vs_yaw']:+.2f}")
    print(f"  {'thr':>4} {'frames':>7} {'epis':>5} {'longest':>8}"
          f" {'nose_mouth up/nod':>26} {'eye_nose up/nod':>24}")
    for row in summary["table"]:
        print(f"  {row['threshold_deg']:>4.0f} {row['frames']:>7} {row['episodes']:>5}"
              f" {row['longest_s']:>8.1f}"
              f" {str(row['nose_mouth_upright']):>26} {str(row['nose_mouth_nod']):>12}"
              f" {str(row['eye_nose_upright']):>11} {str(row['eye_nose_nod']):>12}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Measure the head-nod proxies on recorded clips")
    parser.add_argument("inputs", nargs="*", help="video file(s) or a directory")
    parser.add_argument("--stride", type=int, default=3, help="keep every Nth frame (10 Hz at 30 fps)")
    parser.add_argument("--limit", type=int, default=0, help="max frames per clip (0 = all)")
    parser.add_argument("--csv", default=None, help="write per-frame rows here")
    parser.add_argument("--json", default=None, help="write the summary here")
    parser.add_argument("--from-csv", default=None,
                        help="re-summarise a CSV written by --csv, without re-running MediaPipe")
    args = parser.parse_args(argv)

    if args.from_csv:
        # The summary is a pure function of the per-frame rows, so once the CSV
        # exists (it is the artefact the report quotes) the tables can be
        # rebuilt in a second instead of re-running the teacher on four clips.
        out: dict[str, dict] = {}
        rows = list(csv.DictReader(open(args.from_csv, newline="", encoding="utf-8")))
        by: dict[str, list[dict]] = {}
        for r in rows:
            rec = {k: (v if k == "clip" else float(v)) for k, v in r.items()}
            by.setdefault(r["clip"], []).append(rec)
        for clip, rs in by.items():
            summary = summarise(rs)
            print_summary(Path(clip), {}, summary)
            out[clip] = {"summary": summary}
        if args.json:
            Path(args.json).parent.mkdir(parents=True, exist_ok=True)
            Path(args.json).write_text(json.dumps(out, indent=1), encoding="utf-8")
            print(f"json: {args.json}")
        return 0

    paths: list[Path] = []
    for raw in args.inputs:
        p = Path(raw)
        paths.extend(sorted(p.glob("*.mp4")) if p.is_dir() else [p])

    out_rows: list[dict] = []
    out_summary: dict[str, dict] = {}
    for path in paths:
        rows, meta = measure_clip(path, stride=args.stride, limit=args.limit)
        summary = summarise(rows)
        print_summary(path, meta, summary)
        out_summary[path.name] = {"meta": meta, "summary": summary}
        for row in rows:
            out_rows.append({"clip": path.name, **row})

    if args.csv and out_rows:
        fields = list(out_rows[0].keys())
        Path(args.csv).parent.mkdir(parents=True, exist_ok=True)
        with open(args.csv, "w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=fields)
            writer.writeheader()
            writer.writerows(out_rows)
        print(f"\ncsv: {args.csv} ({len(out_rows)} rows)")
    if args.json and out_summary:
        Path(args.json).parent.mkdir(parents=True, exist_ok=True)
        Path(args.json).write_text(json.dumps(out_summary, indent=1), encoding="utf-8")
        print(f"json: {args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
