"""Measure mouth-openness (MAR) on a clip, in the deployment domain.

This answers three questions with data instead of a literature default:

1. What MAR does a closed mouth have, and what does a yawn have?
2. How long does a yawn stay open? -> the minimum duration a yawn rule needs.
3. Are there open-mouth stretches that are NOT yawns (talking)? -> whether a
   pure MAR threshold is even usable, or a classifier is required.

It also writes a contact sheet of every candidate episode, because a MAR peak
is only a hypothesis until a human has looked at the frame.

    python -m tools.label.mouth_probe data/raw/self --sheets data/raw/self
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import cv2
import numpy as np

from . import config as cfg
from . import degrade, geometry, mouth, probe
from .face_teacher import FaceTeacher
from .frames import iter_frames, video_info

OPEN_THR = 0.35        # provisional; the report below is what settles it
CLOSED_THR = 0.15
MIN_EPISODE_S = 0.6    # shorter than this is speech, not a yawn


def _pct(v: list[float], q: float) -> float:
    return float(np.percentile(np.asarray(v), q)) if v else float("nan")


def scan_clip(path: Path, *, stride: int, scale: float, jpeg_q: int, verbose: bool = True) -> dict:
    """Walk the clip once, return the MAR series and candidate episodes."""
    video_mode = not path.is_dir()
    times: list[float] = []
    values: list[float] = []
    crops: list[np.ndarray] = []   # parallel to `times`, mouth crop at low res
    no_face = 0

    episodes: list[dict] = []
    cur: dict | None = None     # open episode being accumulated
    last_t = 0.0

    with FaceTeacher(cfg.MODEL_PATH, video_mode=video_mode) as teacher:
        for _idx, t_sec, frame in iter_frames(path, stride):
            dev = degrade.simulate_device(frame, cfg.DEVICE_SIZE, jpeg_q, scale=scale)
            landmarks = teacher.detect(dev, int(t_sec * 1000))
            h, w = dev.shape[:2]
            if landmarks is None:
                no_face += 1
                continue
            px = geometry.to_px(landmarks, w, h)
            if geometry.iod_px(px) < cfg.MIN_IOD_PX:
                no_face += 1
                continue

            value = mouth.mar_mediapipe(px)
            times.append(t_sec)
            values.append(value)

            box = mouth.mouth_box(px)
            x0 = max(0, int(round(box[0])))
            y0 = max(0, int(round(box[1])))
            x1 = min(w, int(round(box[0] + box[2])))
            y1 = min(h, int(round(box[1] + box[3])))
            crop = dev[y0:y1, x0:x1].copy() if x1 - x0 >= 8 and y1 - y0 >= 8 else None
            crops.append(crop if crop is not None else np.zeros((8, 8, 3), np.uint8))

            # ---- episode tracking -------------------------------------------
            if value >= OPEN_THR:
                if cur is None:
                    cur = {"start": t_sec, "end": t_sec, "peak": value, "peak_idx": len(values) - 1}
                else:
                    cur["end"] = t_sec
                    if value > cur["peak"]:
                        cur["peak"] = value
                        cur["peak_idx"] = len(values) - 1
                last_t = t_sec
            elif cur is not None:
                dur = cur["end"] - cur["start"]
                if dur >= MIN_EPISODE_S:
                    cur["dur"] = dur
                    episodes.append(cur)
                cur = None

    if cur is not None:
        dur = cur["end"] - cur["start"]
        if dur >= MIN_EPISODE_S:
            cur["dur"] = dur
            episodes.append(cur)

    # Deliberate closures are long; a yawn is not. Nothing here is filtered by
    # the eye state, because a yawn and a blink can coexist.
    result = {
        "clip": str(path),
        "video": video_info(path),
        "stride": stride,
        "scale": scale,
        "frames_with_face": len(values),
        "no_face": no_face,
        "open_thr": OPEN_THR,
        "min_episode_s": MIN_EPISODE_S,
        "mar": {
            "p05": _pct(values, 5), "p25": _pct(values, 25), "p50": _pct(values, 50),
            "p75": _pct(values, 75), "p90": _pct(values, 90), "p99": _pct(values, 99),
            "max": max(values) if values else float("nan"),
            "frac_over_open": float(np.mean(np.asarray(values) >= OPEN_THR)) if values else 0.0,
        },
        "episodes": [
            {"t_start": round(e["start"], 2), "t_end": round(e["end"], 2),
             "dur_s": round(e["dur"], 2), "peak": round(e["peak"], 3),
             "peak_idx": e["peak_idx"]}
            for e in episodes
        ],
        "times": [round(t, 3) for t in times],
        "values": [round(v, 4) for v in values],
    }

    if verbose:
        print_report(result)

    # contact sheet: one tile per episode, taken at the MAR peak
    if episodes:
        tiles = []
        for e in episodes:
            crop = crops[e["peak_idx"]]
            if crop.size == 0:
                continue
            tile = cv2.resize(crop, (160, 160), interpolation=cv2.INTER_AREA)
            tile = cv2.copyMakeBorder(tile, 22, 4, 4, 4, cv2.BORDER_CONSTANT, value=(30, 30, 30))
            label = f"{e['start']:.1f}-{e['end']:.1f}s MAR={e['peak']:.2f}"
            cv2.putText(tile, label, (5, 16), cv2.FONT_HERSHEY_SIMPLEX, 0.38, (0, 255, 255), 1)
            tiles.append(tile)
        if tiles:
            while len(tiles) % 6:
                tiles.append(np.zeros_like(tiles[0]))
            rows = [np.hstack(tiles[i:i + 6]) for i in range(0, len(tiles), 6)]
            result["_sheet"] = np.vstack(rows)
    return result


def print_report(r: dict) -> None:
    m = r["mar"]
    print(f"\n=== {r['clip']} ===")
    print(f"  frames with a face {r['frames_with_face']}, no face {r['no_face']},"
          f" scale {r['scale']:.4f}, stride {r['stride']}")
    print(f"  MAR  p05={m['p05']:.3f} p25={m['p25']:.3f} p50={m['p50']:.3f}"
          f" p75={m['p75']:.3f} p90={m['p90']:.3f} p99={m['p99']:.3f} max={m['max']:.3f}")
    print(f"  frames with MAR >= {r['open_thr']:.2f}: {m['frac_over_open'] * 100:.1f} %")
    print(f"  candidate open episodes >= {r['min_episode_s']:.1f} s: {len(r['episodes'])}")
    for e in r["episodes"]:
        print(f"    {e['t_start']:7.2f}-{e['t_end']:7.2f} s  {e['dur_s']:5.2f} s  peak MAR {e['peak']:.3f}")


def _inputs(arg: str) -> list[Path]:
    p = Path(arg)
    if p.is_dir():
        return sorted(x for x in p.iterdir() if x.suffix.lower() in {".mp4", ".mov", ".avi", ".mkv"})
    return [p]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Measure mouth openness (MAR) in the device domain")
    parser.add_argument("input", help="video file or folder of videos")
    parser.add_argument("--stride", type=int, default=3, help="frame stride (3 ~= 10 Hz)")
    parser.add_argument("--fit", choices=["auto", "none"], default="auto",
                        help="rescale each clip so its median IOD hits --iod-target")
    parser.add_argument("--iod-target", type=float, default=cfg.DEVICE_IOD_PX)
    parser.add_argument("--jpeg-q", type=int, default=cfg.DEFAULT_JPEG_Q)
    parser.add_argument("--json", default=None)
    parser.add_argument("--sheets", default=None, help="directory for episode contact sheets")
    args = parser.parse_args(argv)

    results = []
    for path in _inputs(args.input):
        scale = 1.0
        if args.fit == "auto":
            fit = probe.probe_clip(path, sample=60, jpeg_q=args.jpeg_q,
                                   iod_target=args.iod_target, verbose=False)
            if "error" in fit:
                print(f"{path}: {fit['error']}")
                continue
            scale = float(fit["fit"]["scale"])

        r = scan_clip(path, stride=args.stride, scale=scale, jpeg_q=args.jpeg_q)
        sheet = r.pop("_sheet", None)
        if sheet is not None and args.sheets:
            out = Path(args.sheets) / f"mouth_{path.stem}.jpg"
            out.parent.mkdir(parents=True, exist_ok=True)
            cv2.imwrite(str(out), sheet, [int(cv2.IMWRITE_JPEG_QUALITY), 92])
            print(f"  sheet: {out}")
        results.append(r)

    if args.json:
        out = Path(args.json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(f"\nwrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
