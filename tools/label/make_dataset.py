"""Build an OCEC dataset from video(s) or an image folder.

Usage
-----
    python -m tools.label.make_dataset --input data/raw/session01.mp4 \
        --subject self --condition indoor --glasses none

    python -m tools.label.make_dataset --input data/raw/cew/images \
        --subject auto --condition wild --glasses mixed --stride 1

Outputs
-------
    data/crops/<session>/<sample_id>.png     32x32 grayscale patches
    data/manifests/<session>.csv             one row per patch
    data/crops/<session>/review/*.jpg        annotated frames (optional)

Design notes
------------
* The teacher runs on the degraded frame, never on the original.
* Ambiguous EAR (between the two thresholds) is stored as label -1 and is
  expected to be dropped by the trainer. Do not "fix" it by rounding.
* Nothing is deleted silently: every rejected sample increments a counter that
  is printed at the end, because the reject rate is itself a result to report.
"""

from __future__ import annotations

import argparse
import csv
import sys
from collections import Counter
from pathlib import Path

import cv2

from . import config as cfg
from . import degrade, geometry, probe
from .face_teacher import FaceTeacher
from .frames import iter_frames


def resolve_scale(source: Path, args: argparse.Namespace) -> float:
    """Per-clip rescale that puts the median eye at `--iod-target`.

    `auto` is the default for a video and must not be used for a folder of
    pre-cropped images (CEW etc.), where there is no face context to measure.
    """
    fit = args.fit
    if fit is None:
        fit = "auto" if source.is_file() else "none"
    if fit == "none" or args.mode != "device":
        return 1.0

    result = probe.probe_clip(
        source,
        sample=args.probe_sample,
        jpeg_q=args.jpeg_q,
        iod_target=args.iod_target,
        verbose=True,
    )
    if "error" in result:
        raise SystemExit(
            f"cannot auto-fit {source}: {result['error']}. "
            "Record with the whole face visible, or pass --fit none."
        )
    if not result["fit"]["plausible"]:
        raise SystemExit(
            f"auto-fit for {source} gives scale {result['fit']['scale']:.4f}, outside "
            "0.15-4.0. That means the recording distance or the lens assumption is "
            "wrong; fix the clip rather than the dataset. Override with --fit none."
        )
    return float(result["fit"]["scale"])


def draw_review(frame, px, boxes, ears, labels):
    canvas = frame.copy()
    for (name, box), value, label in zip(boxes.items(), ears.values(), labels.values()):
        x, y, w, h = [int(round(v)) for v in box]
        colour = (0, 0, 255) if label == 1 else (0, 200, 0)
        if label == -1:
            colour = (0, 200, 255)
        cv2.rectangle(canvas, (x, y), (x + w, y + h), colour, 1)
        cv2.putText(
            canvas,
            f"{name} ear={value:.3f}",
            (x, max(12, y - 4)),
            cv2.FONT_HERSHEY_SIMPLEX,
            0.4,
            colour,
            1,
            cv2.LINE_AA,
        )
    return canvas


def run(args: argparse.Namespace) -> int:
    cfg.ensure_dirs()
    source = Path(args.input)
    if not source.exists():
        raise SystemExit(f"input not found: {source}")

    session = args.session or source.stem

    out_dir = Path(args.out) / session
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_dir = Path(args.out).parent / "manifests"
    manifest_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = manifest_dir / f"{session}.csv"

    review_dir = out_dir / "review"
    if args.review_every:
        review_dir.mkdir(parents=True, exist_ok=True)

    stats: Counter[str] = Counter()
    rows: list[dict] = []

    scale = resolve_scale(source, args)
    if args.mode == "device":
        print(f"fit scale    : {scale:.4f} (target IOD {args.iod_target:.1f} px)")
    else:
        print("fit scale    : 1.0000 (native mode, no device simulation)")

    total_frames = 0
    with FaceTeacher(cfg.MODEL_PATH, video_mode=not source.is_dir()) as teacher:
        for frame_idx, t_sec, frame in iter_frames(source, args.stride):
            if args.limit and total_frames >= args.limit:
                break
            total_frames += 1

            if args.mode == "device":
                frame = degrade.simulate_device(frame, cfg.DEVICE_SIZE, args.jpeg_q, scale=scale)

            landmarks = teacher.detect(frame, int(t_sec * 1000))
            if landmarks is None:
                stats["reject_no_face"] += 1
                continue

            h, w = frame.shape[:2]
            px = geometry.to_px(landmarks, w, h)
            iod = geometry.iod_px(px)
            if iod < cfg.MIN_IOD_PX:
                stats["reject_face_too_small"] += 1
                continue

            grey = cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY)
            pitch, yaw, roll = geometry.pose_proxy(px)

            boxes, ears, labels = {}, {}, {}
            for eye in geometry.EYES:
                pts = geometry.eye_points(px, eye)
                value = geometry.ear(pts)
                box = geometry.eye_box(pts, cfg.EYE_BOX_SCALE)
                ears[eye] = value
                boxes[eye] = box
                labels[eye] = geometry.classify_ear(value, args.ear_closed, args.ear_open)

            if args.review_every and total_frames % args.review_every == 0:
                cv2.imwrite(
                    str(review_dir / f"{frame_idx:06d}.jpg"),
                    draw_review(frame, px, boxes, ears, labels),
                    [int(cv2.IMWRITE_JPEG_QUALITY), 85],
                )

            for eye in geometry.EYES:
                patch = degrade.crop_patch(grey, boxes[eye], cfg.PATCH)
                quality = degrade.patch_quality(patch)
                usable, reason = degrade.is_usable(quality, cfg)
                if not usable:
                    stats[f"reject_{reason}"] += 1
                    continue

                label = labels[eye]
                stats["label_closed" if label == 1 else "label_open" if label == 0 else "label_uncertain"] += 1

                sample_id = f"{session}_{frame_idx:06d}_{eye}"
                patch_path = out_dir / f"{sample_id}.png"
                cv2.imwrite(str(patch_path), patch)

                x, y, side, _ = boxes[eye]
                rows.append(
                    {
                        "sample_id": sample_id,
                        "source": str(source),
                        "frame_idx": frame_idx,
                        "t_sec": round(t_sec, 3),
                        "eye": eye,
                        "subject": args.subject,
                        "split": args.split or "",
                        "condition": args.condition,
                        "glasses": args.glasses,
                        "label": label,
                        "ear": round(ears[eye], 4),
                        "iod_px": round(iod, 2),
                        "fit_scale": round(scale, 5),
                        "pitch_proxy": round(pitch, 4),
                        "yaw_proxy": round(yaw, 4),
                        "roll_deg": round(roll, 2),
                        "box_x": round(x, 1),
                        "box_y": round(y, 1),
                        "box_side": round(side, 1),
                        "sharpness": round(quality["sharpness"], 2),
                        "luma_mean": round(quality["luma_mean"], 2),
                        "luma_std": round(quality["luma_std"], 2),
                        "clip_frac": round(quality["clip_frac"], 4),
                        "patch_path": str(patch_path.relative_to(Path(args.out).parent)),
                    }
                )

    with manifest_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=cfg.MANIFEST_COLUMNS)
        writer.writeheader()
        writer.writerows(rows)

    print(f"session      : {session}")
    print(f"frames read  : {total_frames}")
    print(f"samples kept : {len(rows)}")
    print(f"manifest     : {manifest_path}")
    for key in sorted(stats):
        print(f"  {key:26s} {stats[key]}")

    if rows:
        closed = sum(1 for r in rows if r["label"] == 1)
        print(f"  closed/open ratio          {closed / len(rows):.3f}")
    else:
        print("WARNING: no samples produced. Check --mode and the input video.")
    return 0 if rows else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Build OCEC eye-crop dataset")
    parser.add_argument("--input", required=True, help="video file or folder of images")
    parser.add_argument("--out", default=str(cfg.DATA / "crops"), help="output root")
    parser.add_argument("--session", default=None, help="session name (default: input stem)")
    parser.add_argument("--mode", choices=["device", "native"], default="device",
                        help="device = VGA+JPEG simulation (default), native = full resolution")
    parser.add_argument("--jpeg-q", type=int, default=cfg.DEFAULT_JPEG_Q)
    parser.add_argument("--fit", choices=["auto", "none"], default=None,
                        help="auto = rescale the clip so its median IOD hits --iod-target "
                             "(default for video), none = keep the recorded scale")
    parser.add_argument("--iod-target", type=float, default=cfg.DEVICE_IOD_PX,
                        help="target IOD in the 640x480 frame")
    parser.add_argument("--probe-sample", type=int, default=80,
                        help="frames probed for --fit auto")
    parser.add_argument("--stride", type=int, default=3, help="keep every Nth frame")
    parser.add_argument("--limit", type=int, default=0, help="max frames to read (0 = all)")
    parser.add_argument("--review-every", type=int, default=100, help="annotated frame every N (0 = off)")
    parser.add_argument("--subject", default="self")
    parser.add_argument("--split", choices=["", "train", "val", "test"], default="",
                        help="split label written into the manifest; empty = eval-only")
    parser.add_argument("--condition", default="indoor")
    parser.add_argument("--glasses", default="none")
    parser.add_argument("--ear-closed", type=float, default=cfg.EAR_CLOSED)
    parser.add_argument("--ear-open", type=float, default=cfg.EAR_OPEN)
    return parser


if __name__ == "__main__":
    sys.exit(run(build_parser().parse_args()))
