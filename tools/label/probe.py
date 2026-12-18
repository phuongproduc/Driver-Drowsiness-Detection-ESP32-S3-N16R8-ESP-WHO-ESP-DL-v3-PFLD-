"""Measure a self-recorded clip in both domains before building any dataset.

Why this exists
---------------
A phone clip and the deployment camera do not see the same face. The phone is
held ~30 cm from the face and records 728x1092; the ESP32 sees a 640x480 frame
through a 68 degree lens at 50-60 cm. In the phone clip the eye is 150 px wide,
on the device it is ~27 px. Training on the former and deploying on the latter
is the single most common way this kind of project fails.

So for every clip we measure:

  native domain   IOD, EAR, luma, pitch proxy at the recording resolution
  device domain   the same after a uniform rescale that puts the median IOD at
                  `config.DEVICE_IOD_PX`, padding/cropping to VGA, and a JPEG
                  round-trip at the device quality

The rescale factor is a per-clip number, printed here and reused by
`make_dataset --fit auto`. It is deliberately not per-frame: per-frame
normalisation would delete the distance variation that real driving contains.

Usage
-----
    python -m tools.label.probe data/raw/self/face_1.mp4
    python -m tools.label.probe data/raw/self --json data/raw/self/probe.json
"""

from __future__ import annotations

import argparse
import json
import statistics
import sys
from pathlib import Path

import cv2
import numpy as np

from . import config as cfg
from . import degrade, geometry
from .face_teacher import FaceTeacher
from .frames import IMAGE_SUFFIXES, iter_frames, video_info


def _pct(values: list[float], q: float) -> float:
    if not values:
        return float("nan")
    return float(np.percentile(np.asarray(values, dtype=np.float64), q))


def _summary(values: list[float]) -> dict[str, float]:
    if not values:
        return {"n": 0, "p10": float("nan"), "median": float("nan"), "p90": float("nan")}
    return {
        "n": len(values),
        "p10": round(_pct(values, 10), 3),
        "median": round(statistics.median(values), 3),
        "p90": round(_pct(values, 90), 3),
    }


def _stride_for(frames_total: float, target: int) -> int:
    if frames_total <= 0:
        return 1
    return max(1, int(round(frames_total / max(1, target))))


def _measure_frame(frame: np.ndarray, teacher: FaceTeacher, t_ms: int) -> dict | None:
    landmarks = teacher.detect(frame, t_ms)
    if landmarks is None:
        return None

    h, w = frame.shape[:2]
    px = geometry.to_px(landmarks, w, h)
    iod = geometry.iod_px(px)
    if iod < cfg.MIN_IOD_PX:
        return None

    ear_values = {eye: geometry.ear(geometry.eye_points(px, eye)) for eye in geometry.EYES}
    pitch, yaw, roll = geometry.pose_proxy(px)
    luma = float(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY).mean())
    boxes = {
        eye: geometry.eye_box(geometry.eye_points(px, eye), cfg.EYE_BOX_SCALE) for eye in geometry.EYES
    }
    return {
        "iod": iod,
        "ear": ear_values,
        "pitch": pitch,
        "yaw": yaw,
        "roll": roll,
        "luma_frame": luma,
        "boxes": boxes,
    }


def probe_clip(
    path: Path,
    *,
    sample: int = 80,
    jpeg_q: int = cfg.DEFAULT_JPEG_Q,
    device_size: tuple[int, int] = cfg.DEVICE_SIZE,
    iod_target: float = cfg.DEVICE_IOD_PX,
    verbose: bool = True,
) -> dict:
    """Measure one clip and return the numbers `make_dataset` needs."""
    path = Path(path)
    info = video_info(path)
    stride = _stride_for(info["frames"], sample)
    video_mode = not path.is_dir()

    # ---- pass 1: native domain ----
    native_iod: list[float] = []
    native_ear = {eye: [] for eye in geometry.EYES}
    native_pitch: list[float] = []
    native_luma: list[float] = []
    native_frames = 0
    native_no_face = 0

    with FaceTeacher(cfg.MODEL_PATH, video_mode=video_mode) as teacher:
        for frame_idx, t_sec, frame in iter_frames(path, stride):
            native_frames += 1
            m = _measure_frame(frame, teacher, int(t_sec * 1000))
            if m is None:
                native_no_face += 1
                continue
            native_iod.append(m["iod"])
            native_luma.append(m["luma_frame"])
            native_pitch.append(m["pitch"])
            for eye in geometry.EYES:
                native_ear[eye].append(m["ear"][eye])

    if not native_iod:
        result = {
            "clip": str(path),
            "error": "no usable face at native resolution - cannot compute a scale",
            "video": info,
            "native": {"sampled": native_frames, "no_face": native_no_face},
        }
        if verbose:
            print(json.dumps(result, indent=2))
        return result

    median_iod = statistics.median(native_iod)
    scale = degrade.scale_for_iod(median_iod, iod_target)
    # Sanity bound: a factor outside this range means the recording angle or the
    # lens assumption is wrong, and silently continuing would build a dataset in
    # a domain the device never occupies.
    scale_ok = 0.15 <= scale <= 4.0

    # ---- pass 2: device domain with the per-clip scale ----
    dev_iod: list[float] = []
    dev_ear = {eye: [] for eye in geometry.EYES}
    dev_pitch: list[float] = []
    dev_luma_frame: list[float] = []
    dev_box_side: list[float] = []
    patch_luma: list[float] = []
    patch_sharp: list[float] = []
    labels = {"closed": 0, "open": 0, "uncertain": 0}
    usable = 0
    rejects: dict[str, int] = {}
    dev_frames = 0
    dev_no_face = 0
    dev_padded = 0

    with FaceTeacher(cfg.MODEL_PATH, video_mode=video_mode) as teacher:
        for frame_idx, t_sec, frame in iter_frames(path, stride):
            dev = degrade.simulate_device(frame, device_size, jpeg_q, scale=scale)
            if dev.shape[0] != frame.shape[0] or dev.shape[1] != frame.shape[1]:
                dev_padded += 1
            dev_frames += 1
            m = _measure_frame(dev, teacher, int(t_sec * 1000))
            if m is None:
                dev_no_face += 1
                continue

            dev_iod.append(m["iod"])
            dev_luma_frame.append(m["luma_frame"])
            dev_pitch.append(m["pitch"])
            grey = cv2.cvtColor(dev, cv2.COLOR_BGR2GRAY)
            for eye in geometry.EYES:
                dev_ear[eye].append(m["ear"][eye])
                box = m["boxes"][eye]
                dev_box_side.append(box[2])
                patch = degrade.crop_patch(grey, box, cfg.PATCH)
                q = degrade.patch_quality(patch)
                patch_luma.append(q["luma_mean"])
                patch_sharp.append(q["sharpness"])
                is_ok, reason = degrade.is_usable(q, cfg)
                if is_ok:
                    usable += 1
                else:
                    rejects[reason] = rejects.get(reason, 0) + 1
                label = geometry.classify_ear(m["ear"][eye], cfg.EAR_CLOSED, cfg.EAR_OPEN)
                labels["closed" if label == 1 else "open" if label == 0 else "uncertain"] += 1

    total_eyes = sum(labels.values())
    result = {
        "clip": str(path),
        "video": {k: (round(v, 3) if isinstance(v, float) else v) for k, v in info.items()},
        "sample_stride": stride,
        "native": {
            "sampled": native_frames,
            "no_face": native_no_face,
            "iod_px": _summary(native_iod),
            "ear_eye0": _summary(native_ear["eye0"]),
            "ear_eye1": _summary(native_ear["eye1"]),
            "pitch_proxy": _summary(native_pitch),
            "luma": _summary(native_luma),
        },
        "fit": {
            "median_iod_native_px": round(median_iod, 2),
            "target_iod_px": iod_target,
            "scale": round(scale, 5),
            "plausible": bool(scale_ok),
        },
        "device": {
            "sampled": dev_frames,
            "no_face_after_fit": dev_no_face,
            "frame_size": list(device_size),
            "jpeg_q": jpeg_q,
            "iod_px": _summary(dev_iod),
            "ear_eye0": _summary(dev_ear["eye0"]),
            "ear_eye1": _summary(dev_ear["eye1"]),
            "pitch_proxy": _summary(dev_pitch),
            "frame_luma": _summary(dev_luma_frame),
            "eye_box_side_px": _summary(dev_box_side),
            "patch_luma": _summary(patch_luma),
            "patch_sharpness": _summary(patch_sharp),
            "patch_source_px_per_eye": round(
                statistics.median(dev_box_side) / cfg.EYE_BOX_SCALE, 1
            ) if dev_box_side else float("nan"),
            "usable_frac": round(usable / total_eyes, 4) if total_eyes else 0.0,
            "rejects": rejects,
            "labels": labels,
            "closed_frac_of_labelled": round(
                labels["closed"] / max(1, labels["closed"] + labels["open"]), 4
            ),
        },
    }

    if verbose:
        print_report(result)
    return result


def print_report(r: dict) -> None:
    if "error" in r:
        print(f"{r['clip']}\n  ERROR: {r['error']}")
        return
    v = r["video"]
    print(f"\n=== {r['clip']} ===")
    print(
        f"  video         {int(v['width'])}x{int(v['height'])} @ {v['fps']:.2f} fps, "
        f"{int(v['frames'])} frames, {v['duration_s']:.1f} s, stride {r['sample_stride']}"
    )

    n = r["native"]
    print(
        f"  native        face in {n['sampled'] - n['no_face']}/{n['sampled']} sampled frames, "
        f"IOD p10/med/p90 = {n['iod_px']['p10']:.1f} / {n['iod_px']['median']:.1f} / {n['iod_px']['p90']:.1f} px"
    )
    print(
        f"  native EAR    eye0 {n['ear_eye0']['median']:.3f}, eye1 {n['ear_eye1']['median']:.3f} "
        f"(closed < {cfg.EAR_CLOSED}, open > {cfg.EAR_OPEN})"
    )
    print(f"  native luma   {n['luma']['median']:.1f}   pitch proxy {n['pitch_proxy']['median']:.3f}")

    f = r["fit"]
    flag = "" if f["plausible"] else "   <-- IMPLAUSIBLE, check the lens/distance"
    print(
        f"  fit           scale = {f['target_iod_px']:.1f} / {f['median_iod_native_px']:.1f} "
        f"= {f['scale']:.4f}{flag}"
    )

    d = r["device"]
    print(
        f"  device        face in {d['sampled'] - d['no_face_after_fit']}/{d['sampled']} sampled frames, "
        f"IOD p10/med/p90 = {d['iod_px']['p10']:.1f} / {d['iod_px']['median']:.1f} / {d['iod_px']['p90']:.1f} px"
    )
    print(
        f"  device EAR    eye0 {d['ear_eye0']['median']:.3f}, eye1 {d['ear_eye1']['median']:.3f}"
    )
    print(
        f"  eye crop      box side {d['eye_box_side_px']['median']:.1f} px "
        f"-> ~{d['patch_source_px_per_eye']:.1f} px of native eye detail into 32x32"
    )
    print(
        f"  patch quality luma {d['patch_luma']['median']:.1f}, sharpness {d['patch_sharpness']['median']:.1f}, "
        f"usable {d['usable_frac'] * 100:.1f} %  rejects={d['rejects'] or '{}'}"
    )
    lab = d["labels"]
    print(
        f"  labels        closed {lab['closed']}, open {lab['open']}, uncertain {lab['uncertain']} "
        f"-> {d['closed_frac_of_labelled'] * 100:.1f} % closed of labelled"
    )
    print(f"  frame luma    {d['frame_luma']['median']:.1f} (device-domain)")


def _inputs(args: argparse.Namespace) -> list[Path]:
    p = Path(args.input)
    if p.is_dir():
        videos = sorted(x for x in p.iterdir() if x.suffix.lower() in {".mp4", ".mov", ".avi", ".mkv"})
        images = [x for x in p.iterdir() if x.suffix.lower() in IMAGE_SUFFIXES]
        if videos:
            return videos
        if images:
            return [p]
        raise SystemExit(f"no video or images in {p}")
    return [p]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Probe a clip in native and device domain")
    parser.add_argument("input", help="video file, image folder, or folder of videos")
    parser.add_argument("--sample", type=int, default=80, help="frames to probe per clip")
    parser.add_argument("--jpeg-q", type=int, default=cfg.DEFAULT_JPEG_Q)
    parser.add_argument("--iod-target", type=float, default=cfg.DEVICE_IOD_PX)
    parser.add_argument("--json", default=None, help="also write the results here")
    args = parser.parse_args(argv)

    results = [
        probe_clip(p, sample=args.sample, jpeg_q=args.jpeg_q, iod_target=args.iod_target)
        for p in _inputs(args)
    ]

    if args.json:
        out = Path(args.json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(f"\nwrote {out}")

    return 0 if any("error" not in r for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
