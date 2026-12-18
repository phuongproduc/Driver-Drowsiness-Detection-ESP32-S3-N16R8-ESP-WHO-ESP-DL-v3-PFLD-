"""Compare two eye-state models on the same patches under crop misplacement.

    python -m tools.deploy.jitter_sweep --onnx data/models/v4/ocec_int8ready.onnx
    python -m tools.deploy.jitter_sweep --onnx A.onnx --compare B.onnx

The device derives the 32x32 crop from a landmark box, so the eye can sit a few
pixels off centre. This measures what that costs: the eye *content* is shifted
inside the window (which is exactly what a mis-placed box does) and the
classifier is re-scored.
"""
import argparse
import csv
import numpy as np
import cv2
import onnxruntime as ort

SHIFTS = [(0, 0), (1, 0), (2, 0), (3, 0), (4, 0), (-4, 0),
          (0, 2), (0, 3), (0, 4), (0, -4), (2, 2), (4, 4), (-4, -4)]


def shift(im, dx, dy, scale=1.0):
    h, w = im.shape
    if scale != 1.0:
        n = max(4, int(round(w * scale)))
        c = cv2.resize(im, (n, n), interpolation=cv2.INTER_AREA)
        im = cv2.resize(c, (w, h), interpolation=cv2.INTER_LINEAR)
    M = np.float32([[1, 0, dx], [0, 1, dy]])
    return cv2.warpAffine(im, M, (w, h), borderMode=cv2.BORDER_REPLICATE)


def run(onnx, imgs, y, stats):
    sess = ort.InferenceSession(onnx, providers=['CPUExecutionProvider'])
    inp = sess.get_inputs()[0]
    n = len(imgs)

    def score(batch):
        p = np.zeros(n, np.float32)
        for i, im in enumerate(batch):
            out = sess.run(None, {inp.name: im[None, None].astype(np.float32)})[0].reshape(-1)[0]
            p[i] = 1 / (1 + np.exp(-out))
        return p

    base = score(imgs)
    acc = ((base > 0.5) == y).mean()
    stats.append(('clean', acc, 0.0))
    worst = (1.0, None)
    for dx, dy in SHIFTS[1:]:
        p = score([shift(im, dx, dy) for im in imgs])
        a = (((p > 0.5).astype(int)) == y).mean()
        flip = (((p > 0.5) != (base > 0.5))).mean()
        stats.append(('dx%+d dy%+d' % (dx, dy), a, flip))
        if a < worst[0]:
            worst = (a, 'dx%+d dy%+d' % (dx, dy))
    scales = []
    for s in (0.90, 1.10):
        p = score([shift(im, 0, 0, s) for im in imgs])
        scales.append((s, (((p > 0.5).astype(int)) == y).mean()))
    return base, worst, scales


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--onnx', required=True)
    ap.add_argument('--compare', default=None)
    ap.add_argument('--manifest', default='data/manifests/self_bright.csv')
    ap.add_argument('--n', type=int, default=400)
    ap.add_argument('--stride', type=int, default=6)
    args = ap.parse_args()

    rows = [r for r in csv.DictReader(open(args.manifest)) if r['label'] in ('0', '1')]
    sub = rows[::args.stride][:args.n]
    imgs = [cv2.imread('data/' + r['patch_path'], cv2.IMREAD_GRAYSCALE).astype(np.float32) for r in sub]
    y = np.array([int(r['label']) for r in sub])
    print('%s: n=%d open=%d closed=%d' % (args.manifest, len(sub), (y == 0).sum(), (y == 1).sum()))

    results = {}
    for tag, path in (('A', args.onnx), ('B', args.compare)):
        if not path:
            continue
        st = []
        base, worst, scales = run(path, imgs, y, st)
        results[tag] = (path, st, worst, scales, base)
        print('\n[%s] %s' % (tag, path))
        print('  %-12s %6s %7s' % ('shift', 'acc', 'flip'))
        for name, a, f in st:
            print('  %-12s %6.3f %7.3f' % (name, a, f))
        print('  scale: ' + '  '.join('x%.2f %.3f' % (s, a) for s, a in scales))
        print('  worst shift %s acc %.3f' % (worst[1], worst[0]))

    if 'A' in results and 'B' in results:
        pa, pb = results['A'][4], results['B'][4]
        print('\nA vs B on clean patches: agree %.3f  max|dp| %.3f'
              % (((pa > 0.5) == (pb > 0.5)).mean(), np.abs(pa - pb).max()))


if __name__ == '__main__':
    main()
