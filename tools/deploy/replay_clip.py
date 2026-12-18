"""Replay the whole detection stack over a recorded clip.

Every part of the decision path is already decided before hardware arrives:

    patch -> OCEC P(closed) -> observability gate -> PERCLOS -> level

The firmware's version of that path is `main/drowsiness.cpp`, unit-tested on
the host. This script is a *mirror* of it, driven by the real per-frame patches
of a clip, so the question "does a 3 s closure actually raise MICROSLEEP, and
does normal gaze stay AWAKE?" can be answered now instead of after the camera
arrives.

The mirror must stay faithful. The parameters are the same defaults, dt is
capped identically, unobserved time is not credited to PERCLOS, and the closed
run is reset after `grace_unobserved_ms` of blindness.

    python -m tools.deploy.replay_clip --manifests data/manifests/self_dim.csv

Ground truth here is the teacher's label, not a human annotation: a "closure
event" is a contiguous stretch where the teacher says closed for >= 1.2 s.
"""

from __future__ import annotations

import argparse
import csv
import sys
from collections import defaultdict
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]

# Defaults copied from firmware/main/drowsiness.hpp. Keep them in sync.
WINDOW_MS = 60000
MIN_SPAN_MS = 20000
WARMUP_MS = 3000
PERCLOS_ENTER = 0.15
PERCLOS_EXIT = 0.10
MICROSLEEP_MS = 1000
MIN_COVERAGE = 0.60
CONFIDENT_EDGE = 0.08
CLOSED_P = 0.50
MAX_DT_MS = 250
GRACE_UNOBS_MS = 300

LEVELS = ("INIT", "AWAKE", "DROWSY", "MICROSLEEP", "UNRELIABLE")


class Monitor:
    """Faithful mirror of DrowsinessMonitor (drowsiness.cpp)."""

    def __init__(self):
        self.buckets: dict[int, list[int]] = {}   # sec -> [obs_ms, closed_ms]
        self.started = False
        self.start_ms = 0
        self.last_ms = 0
        self.closed_run = 0
        self.unobs_run = 0
        self.latch = False
        self.span_reached = False
        self.perclos = 0.0
        self.coverage = 0.0
        self.level = "INIT"

    def update(self, now_ms: int, obs: str, p_left: float, p_right: float) -> None:
        if not self.started:
            self.started = True
            self.start_ms = now_ms
            self.last_ms = now_ms
        real_dt = now_ms - self.last_ms
        dt = min(real_dt, MAX_DT_MS)
        self.last_ms = now_ms

        observed = False
        closed = False
        if obs == "OBSERVABLE":
            vals = [p for p in (p_left, p_right) if abs(p - 0.5) >= CONFIDENT_EDGE]
            if vals:
                observed = True
                closed = (sum(vals) / len(vals)) > CLOSED_P

        if observed and dt > 0:
            sec = now_ms // 1000
            b = self.buckets.setdefault(sec, [0, 0])
            b[0] += dt
            if closed:
                b[1] += dt

        span = min(now_ms - self.start_ms, WINDOW_MS)
        if span >= WINDOW_MS:
            self.span_reached = True
        now_sec = now_ms // 1000
        win_secs = (WINDOW_MS + 999) // 1000
        obs_ms = closed_ms = 0
        for sec, (o, c) in self.buckets.items():
            if sec > now_sec or now_sec - sec >= win_secs:
                continue
            obs_ms += o
            closed_ms += c
        self.perclos = closed_ms / obs_ms if obs_ms else 0.0
        self.coverage = obs_ms / span if span else 0.0
        reliable = span >= WARMUP_MS and self.coverage >= MIN_COVERAGE

        if observed:
            self.unobs_run = 0
            self.closed_run = self.closed_run + dt if closed else 0
        else:
            self.unobs_run += real_dt
            if self.unobs_run > GRACE_UNOBS_MS:
                self.closed_run = 0

        if span < WARMUP_MS:
            self.level = "INIT"
            return
        if observed and self.closed_run >= MICROSLEEP_MS:
            self.level = "MICROSLEEP"
            return
        if not reliable:
            self.level = "UNRELIABLE"
            return
        if span < MIN_SPAN_MS:
            self.level = "AWAKE"
            return
        if self.perclos >= PERCLOS_ENTER:
            self.latch = True
        elif self.perclos <= PERCLOS_EXIT:
            self.latch = False
        self.level = "DROWSY" if self.latch else "AWAKE"


def load_rows(manifest: Path):
    """Group manifest rows by frame, sorted by time."""
    frames: dict[int, dict] = {}
    with manifest.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            idx = int(row["frame_idx"])
            f = frames.setdefault(idx, {"t": float(row["t_sec"]), "eyes": {}, "label": {}})
            f["eyes"][row["eye"]] = row
            f["label"][row["eye"]] = int(row["label"])
    return [frames[i] for i in sorted(frames)]


def predict(rows, sess, data_root: Path, size: int) -> list[dict]:
    import onnxruntime as ort

    provider = ort.InferenceSession(str(sess), providers=["CPUExecutionProvider"])
    name = provider.get_inputs()[0].name
    out = []
    for f in rows:
        ps = {}
        for eye, row in f["eyes"].items():
            patch = cv2.imread(str(data_root / row["patch_path"]), cv2.IMREAD_GRAYSCALE)
            if patch is None:
                continue
            if patch.shape != (size, size):
                patch = cv2.resize(patch, (size, size), interpolation=cv2.INTER_AREA)
            x = patch.astype(np.float32)[None, None]
            logit = float(provider.run(None, {name: x})[0].reshape(-1)[0])
            ps[eye] = 1.0 / (1.0 + np.exp(-logit))
        out.append({"t": f["t"], "p": ps, "label": f["label"]})
    return out


def per_frame_p(f: dict) -> float | None:
    """The number the monitor acts on: mean of the eyes it could see."""
    ps = list(f["p"].values())
    if not ps:
        return None
    return sum(ps) / len(ps)


def confidence_block(frames: list[dict], edge: float = CONFIDENT_EDGE) -> dict:
    """What the model thought, split by the teacher's label.

    This is the number that matters for glasses.  A frame where the eye is
    shut but the model says *open with confidence* is a false negative the
    observability gate cannot catch: ``|p-0.5|`` is large, so the frame is
    admitted as OBSERVABLE and counted as an open eye, which drags PERCLOS
    down exactly when it should be rising.

    A frame where the eye is shut and the model is *unsure* (``|p-0.5| <
    edge``) is the benign failure: the gate calls it EYES_HIDDEN and PERCLOS is
    frozen instead of being fed a wrong number.
    """
    margins, hidden = [], 0
    closed_n = closed_hit = closed_conf_open = 0
    closed_ps: list[float] = []
    open_n = open_hit = open_conf_closed = 0
    open_ps: list[float] = []
    for f in frames:
        p = per_frame_p(f)
        if p is None:
            continue
        margins.append(abs(p - 0.5))
        if abs(p - 0.5) < edge:
            hidden += 1
        labels = [l for l in f["label"].values() if l in (0, 1)]
        if not labels:
            continue
        teacher_closed = (sum(labels) / len(labels)) > 0.5
        if teacher_closed:
            closed_n += 1
            closed_ps.append(p)
            closed_hit += p > CLOSED_P
            closed_conf_open += p < CLOSED_P - edge
        else:
            open_n += 1
            open_ps.append(p)
            open_hit += p <= CLOSED_P
            open_conf_closed += p > CLOSED_P + edge

    def pct(vals: list[float], q: float) -> float:
        return float(np.percentile(vals, q)) if vals else float("nan")

    n = max(len(margins), 1)
    return {
        "margin_p05": pct(margins, 5),
        "margin_p50": pct(margins, 50),
        "hidden_frac": hidden / n,
        "closed_n": closed_n,
        "closed_recall": (closed_hit / closed_n) if closed_n else None,
        "closed_p50": pct(closed_ps, 50),
        "closed_conf_open_frac": (closed_conf_open / closed_n) if closed_n else None,
        "open_n": open_n,
        "open_recall": (open_hit / open_n) if open_n else None,
        "open_p50": pct(open_ps, 50),
        "open_conf_closed_frac": (open_conf_closed / open_n) if open_n else None,
    }


def closure_events(frames: list[dict], min_ms: int) -> list[tuple[float, float]]:
    """Teacher-labelled closed stretches, as (t_start, t_end) in seconds."""
    events, start, last = [], None, None
    for f in frames:
        labels = [l for l in f["label"].values() if l in (0, 1)]
        closed = bool(labels) and (sum(labels) / len(labels) > 0.5)
        if closed:
            start = f["t"] if start is None else start
            last = f["t"]
        elif start is not None:
            if last - start >= min_ms / 1000.0:
                events.append((start, last))
            start = None
    if start is not None and last - start >= min_ms / 1000.0:
        events.append((start, last))
    return events


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Replay OCEC + PERCLOS over a clip")
    parser.add_argument("--onnx", default=str(ROOT / "data/models/v4/ocec_int8ready.onnx"))
    parser.add_argument("--manifests", nargs="+", required=True)
    parser.add_argument("--data-root", default=str(ROOT / "data"))
    parser.add_argument("--size", type=int, default=32)
    parser.add_argument("--event-ms", type=int, default=1200,
                        help="a teacher-closed stretch at least this long counts as an event")
    args = parser.parse_args(argv)

    for manifest in args.manifests:
        rows = load_rows(Path(manifest))
        frames = predict(rows, args.onnx, Path(args.data_root), args.size)
        if not frames:
            print(f"{manifest}: no frames")
            continue

        mon = Monitor()
        timeline = []
        for f in frames:
            eye = f["p"]
            pl = eye.get("eye0", 0.5)
            pr = eye.get("eye1", 0.5)
            # Observability exactly as app_main.cpp decides it.
            if f["t"] * 1000 < WARMUP_MS:
                obs = "WARMUP"
            elif abs(pl - 0.5) < CONFIDENT_EDGE and abs(pr - 0.5) < CONFIDENT_EDGE:
                obs = "EYES_HIDDEN"
            else:
                obs = "OBSERVABLE"
            mon.update(int(f["t"] * 1000), obs, pl, pr)
            timeline.append({"t": f["t"], "level": mon.level, "perclos": mon.perclos,
                             "cov": mon.coverage, "run": mon.closed_run})

        events = closure_events(rows, args.event_ms)

        # A microsleep episode is a maximal run of MICROSLEEP frames, with short
        # gaps merged: the level can flicker between MICROSLEEP and AWAKE for a
        # frame or two, and counting those as separate episodes would inflate
        # the count.
        raw, start = [], None
        for s in timeline:
            if s["level"] == "MICROSLEEP":
                start = s["t"] if start is None else start
                last = s["t"]
            elif start is not None:
                raw.append((start, last))
                start = None
        if start is not None:
            raw.append((start, last))
        episodes: list[list[float]] = []
        for e in raw:
            if episodes and e[0] - episodes[-1][1] <= 0.3:
                episodes[-1][1] = e[1]
            else:
                episodes.append([e[0], e[1]])

        # A closure event is "hit" if a microsleep episode overlaps it.
        hit = [e for e in events
               if any(not (ep[1] < e[0] or ep[0] > e[1] + 0.5) for ep in episodes)]

        # For every episode, ask the teacher whether the eye was actually closed.
        # An episode explained by a closure shorter than --event-ms is not a
        # false alarm, it is the detector reacting to a real short closure.
        explained, unexplained = 0, []
        for ep in episodes:
            nearby = [f for f in frames if ep[0] - 0.3 <= f["t"] <= ep[1] + 0.3]
            closed_frac = 0.0
            if nearby:
                closed_frac = sum(
                    1 for f in nearby
                    if f["label"] and (sum(f["label"].values()) / len(f["label"])) > 0.5
                ) / len(nearby)
            if closed_frac > 0.5:
                explained += 1
            else:
                unexplained.append((ep[0], ep[1], closed_frac))
        matched_events = len(hit)

        n = len(timeline)
        share = {lvl: sum(1 for s in timeline if s["level"] == lvl) / n for lvl in LEVELS}
        transitions = sum(1 for a, b in zip(timeline, timeline[1:]) if a["level"] != b["level"])
        dur = timeline[-1]["t"] - timeline[0]["t"]
        print(f"\n=== {Path(manifest).name} ===  {dur:.0f} s, {n} frames, "
              f"{len(events)} teacher closure events >= {args.event_ms} ms")
        print(f"  time in level   " + "  ".join(f"{k}={v * 100:.1f}%" for k, v in share.items() if v > 0.001))
        print(f"  final PERCLOS   {timeline[-1]['perclos']:.3f}  coverage {timeline[-1]['cov']:.2f}")
        conf = confidence_block(frames)
        print(f"  confidence      |p-0.5| p05/p50 = {conf['margin_p05']:.2f}/{conf['margin_p50']:.2f}"
              f", {conf['hidden_frac'] * 100:.1f}% of frames would be EYES_HIDDEN")
        if conf["closed_n"]:
            print(f"  teacher closed  n={conf['closed_n']:4d}  recall {conf['closed_recall'] * 100:5.1f}%"
                  f"  p50 {conf['closed_p50']:.2f}  confidently-open {conf['closed_conf_open_frac'] * 100:4.1f}%"
                  f" (a miss the gate cannot see)")
        if conf["open_n"]:
            print(f"  teacher open    n={conf['open_n']:4d}  recall {conf['open_recall'] * 100:5.1f}%"
                  f"  p50 {conf['open_p50']:.2f}  confidently-closed {conf['open_conf_closed_frac'] * 100:4.1f}%")
        print(f"  closures hit    {matched_events}/{len(events)}")
        for e0, e1 in events:
            if not any(not (ep[1] < e0 or ep[0] > e1 + 0.5) for ep in episodes):
                at = [s for s in timeline if e0 <= s["t"] <= e1]
                lvl = max(set(s["level"] for s in at), key=lambda l: sum(1 for s in at if s["level"] == l))
                print(f"    MISSED {e0:.1f}-{e1:.1f} s, mostly {lvl}"
                      f" (coverage {min(s['cov'] for s in at):.2f})")
        print(f"  microsleep episodes {len(episodes)}: {explained} explained by a teacher closure "
              f"(any length), {len(unexplained)} unexplained")
        for t0, t1, frac in unexplained[:5]:
            print(f"    UNEXPLAINED {t0:.1f}-{t1:.1f} s (teacher closed {frac * 100:.0f}% of it)")
        print(f"  level transitions {transitions} over {dur:.0f} s "
              f"({transitions / max(dur, 1) * 60:.0f}/min) - level chatter is what a buzzer would hear")
    return 0


if __name__ == "__main__":
    sys.exit(main())
