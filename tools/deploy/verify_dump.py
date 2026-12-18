"""Check that what the device classified is what the host thinks it classified.

The firmware can dump, for the first all-open and the first all-closed frame,
the exact model-input int8 tensor the eye classifier consumed (32x32 for v4,
48x48 for v5). That makes the device reproducible off-target: run the same
tensor through the same int8-ready ONNX and the two probabilities must agree.
If they do not, the dump is not faithful (once it was not - a re-crop of the
frame scored 0.17 on an eye the device scored 0.99, which cost a day).

    python -m tools.deploy.verify_dump --log proto2.log \
        --onnx data/models/v5_candidate/ocec_folded.onnx --png preview/pairs.png

The dump length gives the input side, so the same tool verifies both models.
Also prints the row of the darkest scanline, which is where the lid edge sits:
an open eye's darkest row is just above the middle, so compare it with the
same-sized training crops when checking the framing.
"""
import argparse
import base64
import re

import cv2
import numpy as np
import onnxruntime as ort


def blocks(lines):
    """[(state, p_left, p_right, bytes)] for every EYEDUMP in the log."""
    out = []
    state, p = None, (None, None)
    cur = None
    for raw in lines:
        s = re.sub(r'\x1b\[[0-9;]*m', '', raw).strip()
        m = re.match(r'EYEDUMP_STATE (\w+)', s)
        if m:
            state = m.group(1)
        m = re.match(r'EYEDUMP_P L=([-\d.]+) R=([-\d.]+)', s)
        if m:
            p = (float(m.group(1)), float(m.group(2)))
        if s.startswith('EYEDUMP_BEGIN'):
            cur = []
            continue
        if s.startswith('EYEDUMP_END'):
            if cur is not None:
                txt = re.sub(r'[^A-Za-z0-9+/=]', '', ''.join(cur)).rstrip('=')
                txt += '=' * (-len(txt) % 4)
                out.append((state, p[0], p[1], base64.b64decode(txt)))
            cur = None
            continue
        if cur is not None and not s.startswith(('boxes ', 'face box', 'fix ', 'EYEDUMP_P')):
            cur.append(s)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--log', required=True)
    ap.add_argument('--onnx', default='data/models/v5_candidate/ocec_folded.onnx')
    ap.add_argument('--png', default=None)
    ap.add_argument('--rows', type=int, default=0,
                    help='input side; 0 infers it from the EYEDUMP length')
    # The device's input tensor is int8 with exponent +1, so one int8 step is
    # *two* grey levels: the stored bytes are half the pixel value. The host
    # model takes those bytes as-is (it was exported with the same input
    # quantisation), but the panels must be scaled back up or every eye looks
    # twice as dark as it is.
    ap.add_argument('--exp', type=int, default=1)
    args = ap.parse_args()

    blocks_ = blocks(open(args.log, 'r', encoding='utf-8', errors='ignore').read().splitlines())
    if not blocks_:
        print('no EYEDUMP in %s' % args.log)
        return 1

    sess = ort.InferenceSession(args.onnx, providers=['CPUExecutionProvider'])
    inp = sess.get_inputs()[0]

    def host_p(patch):
        out = sess.run(None, {inp.name: patch[None, None].astype(np.float32)})[0].reshape(-1)[0]
        return float(1 / (1 + np.exp(-out)))

    side = args.rows
    if side <= 0:
        side = int(round((len(blocks_[0][3]) / 2) ** 0.5))
    pixels = side * side
    if pixels <= 0 or 2 * pixels != len(blocks_[0][3]):
        print('bad EYEDUMP length %d for %dx%d input'
              % (len(blocks_[0][3]), side, side))
        return 1

    tiles = []
    print('%-6s %-3s %8s %8s %8s %6s %6s %6s' %
          ('state', 'eye', 'dev p', 'host p', 'curr', 'mean', 'std', 'row'))
    print('  (mean/std/row are on the 0..255 scale the model was trained on)')
    for state, pl, pr, blob in blocks_:
        if len(blob) != 2 * pixels:
            print('skip %s: dump has %d bytes, expected %d' %
                  (state, len(blob), 2 * pixels))
            continue
        for name, off, dev in (('L', 0, pl), ('R', pixels, pr)):
            im = np.frombuffer(blob, dtype=np.uint8, count=pixels, offset=off).reshape(side, side)
            hp = host_p(im)
            disp = np.clip(im.astype(np.uint16) << args.exp, 0, 255).astype(np.uint8)
            row = int(np.argmin(disp.mean(axis=1)))
            print('%-6s %-3s %8.4f %8.4f %8.4f %6.1f %6.1f %6d'
                  % (state, name, dev, hp, abs(hp - dev), disp.mean(), disp.std(), row))
            tiles.append((state, name, dev, hp, disp))
        print()

    if args.png:
        sc = 12
        h = w = side * sc
        rows = max(1, (len(tiles) + 1) // 2)
        canvas = np.full((rows * (h + 24), 2 * (w + 10), 3), 40, np.uint8)
        for i, (state, name, dev, hp, im) in enumerate(tiles):
            r, c = divmod(i, 2)
            y0, x0 = r * (h + 24) + 20, c * (w + 10) + 5
            big = cv2.resize(im, (w, h), interpolation=cv2.INTER_NEAREST)
            canvas[y0:y0 + h, x0:x0 + w] = cv2.cvtColor(big, cv2.COLOR_GRAY2BGR)
            cv2.putText(canvas, '%s %s  dev %.2f  host %.2f' % (state, name, dev, hp),
                        (x0, y0 - 5), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (230, 230, 230), 1,
                        cv2.LINE_AA)
        cv2.imwrite(args.png, canvas)
        print('wrote %s' % args.png)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
