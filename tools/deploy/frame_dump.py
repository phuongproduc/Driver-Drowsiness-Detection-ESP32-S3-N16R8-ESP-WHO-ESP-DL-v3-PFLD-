"""Draw the eye boxes on the frame they came from.

The serial log now carries a JPGDUMP right after each EYEDUMP, in the same
frame. Reading the 32x32 crops alone cannot answer "is that dark band the eye
or the eyebrow"; this puts the boxes on the picture.

    python tools/deploy/frame_dump.py LOG OUTDIR [--exp 1]

Writes OUTDIR/frame_<state>.png and prints the box luma means.
"""
import argparse
import base64
import re
from pathlib import Path

import cv2
import numpy as np

BOXES = re.compile(
    r"^boxes L=(-?\d+),(-?\d+),(-?\d+),(-?\d+) R=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
FACE = re.compile(r"^face box=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
STATE = re.compile(r"^EYEDUMP_STATE (\w+)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("outdir")
    ap.add_argument("--exp", type=int, default=1)
    args = ap.parse_args()

    raw = re.sub(r"\x1b\[[0-9;]*m", "", Path(args.log).read_text(encoding="utf-8", errors="replace"))
    lines = [l.strip() for l in raw.splitlines()]

    out = Path(args.outdir)
    out.mkdir(parents=True, exist_ok=True)
    state, boxes, face = None, None, None
    i = 0
    n = 0
    while i < len(lines):
        s = lines[i]
        m = STATE.match(s)
        if m:
            state = m.group(1)
        m = BOXES.match(s)
        if m:
            v = [int(x) for x in m.groups()]
            boxes = (v[0:4], v[4:8])
        m = FACE.match(s)
        if m:
            face = tuple(int(x) for x in m.groups())
        if s.startswith("JPGDUMP_BEGIN"):
            parts = []
            i += 1
            while i < len(lines) and not lines[i].startswith("JPGDUMP_END"):
                t = re.sub(r"[^A-Za-z0-9+/=]", "", lines[i])
                if t:
                    parts.append(t)
                i += 1
            txt = "".join(parts).rstrip("=")
            txt += "=" * (-len(txt) % 4)
            blob = base64.b64decode(txt)
            img = cv2.imdecode(np.frombuffer(blob, np.uint8), cv2.IMREAD_COLOR)
            if img is None:
                print("state=%s: JPEG did not decode (%d bytes)" % (state, len(blob)))
            else:
                if boxes is not None:
                    cv2.rectangle(img, boxes[0][:2], boxes[0][2:], (0, 255, 0), 2)
                    cv2.rectangle(img, boxes[1][:2], boxes[1][2:], (0, 200, 255), 2)
                if face is not None:
                    cv2.rectangle(img, face[:2], face[2:], (60, 60, 255), 1)
                name = out / ("frame_%s.png" % (state or n))
                cv2.imwrite(str(name), img)
                print("state=%s %dx%d boxes L=%s R=%s -> %s" %
                      (state, img.shape[1], img.shape[0], boxes[0] if boxes else "?",
                       boxes[1] if boxes else "?", name))
                if boxes is not None:
                    g = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
                    for tag, b in (("L", boxes[0]), ("R", boxes[1])):
                        x0, y0, x1, y1 = b
                        x0, y0 = max(0, x0), max(0, y0)
                        x1, y1 = min(g.shape[1], x1), min(g.shape[0], y1)
                        if x1 > x0 and y1 > y0:
                            patch = g[y0:y1, x0:x1]
                            print("   %s %dx%d mean=%.0f std=%.0f" %
                                  (tag, x1 - x0, y1 - y0, patch.mean(), patch.std()))
            n += 1
        i += 1
    if n == 0:
        print("no JPGDUMP in %s (is EYE_DUMP_FRAME > 0?)" % args.log)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
