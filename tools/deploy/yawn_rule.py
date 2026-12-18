"""Python mirror of `firmware/main/yawn.cpp`, for replaying a clip.

The firmware rule is the thing that ships, so the replay must use the same
rule, not a simplified threshold sweep: hysteresis (0.20 / 0.12), 800 ms of
continuous opening, a 2 s refractory window, a stale-landmark timeout, and the
same "only observed time counts" clock.

`tools/deploy/replay_clip.py` mirrors the drowsiness monitor for the same
reason; this is the yawn half. Because it is a mirror, `firmware/test/
yawn_test.cpp` is the specification and `--selftest` re-checks the cases that
test pins down.
"""

from __future__ import annotations

from dataclasses import dataclass, field

# Must match yawn.cpp.
MAX_SAMPLE_GAP_MS = 600
HISTORY = 8


@dataclass
class YawnParams:
    mar_enter: float = 0.20
    mar_exit: float = 0.12
    min_ms: int = 800
    refractory_ms: int = 2000
    stale_ms: int = 1500
    window_ms: int = 60000


@dataclass
class Yawn:
    start_ms: int
    end_ms: int = -1
    peak: float = 0.0
    counted_ms: int = -1
    lost: bool = False  # ended because the landmarks went away

    @property
    def duration_ms(self) -> int:
        return max(0, self.end_ms - self.start_ms) if self.end_ms >= 0 else 0


@dataclass
class Replay:
    yawns: list[Yawn] = field(default_factory=list)
    recent: int = 0
    open_ms_at_end: int = 0
    ever_opened: bool = False


def replay(times_ms: list[int], values: list[float], p: YawnParams | None = None) -> Replay:
    """Feed (t, MAR) samples through the firmware state machine.

    `values` may contain -1.0 for "no usable landmarks", exactly as the
    firmware passes `mar = -1, valid = false`.
    """
    p = p or YawnParams()
    out = Replay()

    have_sample = False
    last_valid = 0
    mouth_open = False
    open_ms = 0
    counted = False
    last_yawn_ms = 0
    blocked_until = 0
    current: Yawn | None = None
    history: list[int] = []

    def close(t: int, lost: bool) -> None:
        nonlocal current, mouth_open, open_ms, counted, blocked_until
        if current is not None:
            current.end_ms = t
            current.lost = lost
            if counted:
                # It was already appended when it crossed min_ms, exactly as
                # the firmware increments its counter at that moment.
                blocked_until = last_yawn_ms + p.refractory_ms
        current = None
        mouth_open = False
        open_ms = 0
        counted = False

    for t, mar in zip(times_ms, values):
        mar_ok = mar >= 0.0

        if not mar_ok:
            if mouth_open and have_sample and (t - last_valid) > p.stale_ms:
                # The last observed moment was `last_valid`, not `t`.
                close(last_valid, lost=True)
                have_sample = False
            out.recent = sum(1 for h in history if t - h < p.window_ms)
            continue

        gap = (t - last_valid) if have_sample else 0
        gap = min(gap, MAX_SAMPLE_GAP_MS)
        last_valid = t
        have_sample = True

        if mouth_open:
            open_ms += gap
            if mar <= p.mar_exit:
                close(t, lost=False)
        elif mar >= p.mar_enter and t >= blocked_until:
            mouth_open = True
            open_ms = gap
            counted = False
            current = Yawn(start_ms=t, peak=mar)
            out.ever_opened = True

        if mouth_open and current is not None:
            current.peak = max(current.peak, mar)
            if not counted and open_ms >= p.min_ms:
                counted = True
                last_yawn_ms = t
                current.counted_ms = t
                out.yawns.append(current)
                history.append(t)
                del history[:-HISTORY]

        out.recent = sum(1 for h in history if t - h < p.window_ms)

    out.open_ms_at_end = open_ms
    return out


def _selftest() -> int:
    """The cases from `firmware/test/yawn_test.cpp` that pin the rule."""
    ok = True

    def check(name: str, got, want) -> None:
        nonlocal ok
        if got != want:
            ok = False
            print(f"  FAIL {name}: got {got!r}, want {want!r}")

    # 500 ms open -> nothing.
    check("short open", len(replay([500, 1000, 1500], [0.45, 0.45, 0.03]).yawns), 0)

    # One open sample is never a yawn.
    check("one sample", len(replay([500], [0.45]).yawns), 0)

    # 1 s of open mouth -> exactly one yawn, however long it stays open.
    long_open = replay([500, 1000, 1500, 2000, 2500, 3000], [0.45] * 6)
    check("1 s open", len(long_open.yawns), 1)
    check("long open", long_open.yawns[0].counted_ms, 1500)

    # A dip into the hysteresis band must not split the episode.
    dip = replay([500, 1000, 1500, 2000, 2500, 2500], [0.45, 0.45, 0.15, 0.45, 0.15, 0.03])
    check("dip in band", len(dip.yawns), 1)

    # Re-opening inside the refractory window must not count again.
    prefix_t = [500, 1000, 1500, 2000, 2500, 3000, 3500]
    prefix_v = [0.45, 0.45, 0.45, 0.03, 0.45, 0.45, 0.45]
    refr = replay(prefix_t, prefix_v)
    check("refractory still 1 at 3.5 s", len(refr.yawns), 1)
    # ...but the re-opened mouth does count once it has earned 800 ms itself.
    refr2 = replay([*prefix_t, 4000, 4500], [*prefix_v, 0.45, 0.03])
    check("refractory then counts", len(refr2.yawns), 2)

    # A 2 s landmark gap ends the episode and is not credited: after the gap
    # the new stretch still has to earn its own 800 ms.
    ts = [500, 1000, 1500, 2000, 2500, 3000, 3500, 4000, 4500]
    vs = [0.45, 0.45, -1.0, -1.0, -1.0, -1.0, 0.45, 0.45, 0.03]
    check("stale gap not counted", len(replay(ts, vs).yawns), 0)
    # One more sample and it has genuinely been open for 800 ms.
    vs2 = [0.45, 0.45, -1.0, -1.0, -1.0, -1.0, 0.45, 0.45, 0.45, 0.03]
    ts2 = [500, 1000, 1500, 2000, 2500, 3000, 3500, 4000, 4500, 5000]
    check("stale gap then real yawn", len(replay(ts2, vs2).yawns), 1)

    # Three yawns inside the window, then a long quiet stretch.
    ts, vs = [], []
    t = 0
    for _ in range(3):
        for _ in range(3):
            t += 500
            ts.append(t)
            vs.append(0.45)
        for _ in range(4):
            t += 500
            ts.append(t)
            vs.append(0.03)
    three = replay(ts, vs)
    check("three yawns", len(three.yawns), 3)
    check("recent 3", three.recent, 3)

    print("yawn_rule selftest", "PASSED" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    import sys

    sys.exit(_selftest())
