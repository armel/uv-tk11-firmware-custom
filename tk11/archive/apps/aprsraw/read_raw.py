#!/usr/bin/env python3
"""Reads the bits recorded with APRS Raw: which frames decode, and what is wrong with the others.

    python3 tk11/archive/apps/aprsraw/read_raw.py tk11/archive/outputs/<date>-screens.txt [--runs]
"""
import collections, sys

NAMES = "ABC"
SAMPLES = {0: 2, 1: 4, 2: 4}        # in a bit


def transmissions(path):
    """What show() of aprsraw_app.c put on the screen: one dictionary for each transmission."""
    seen = set()
    for line in open(path):
        when, data = line.split()
        rows = bytes.fromhex(data)
        dot = lambda x, y: rows[y * 16 + (x >> 3)] >> (x & 7) & 1
        column = lambda x, line: sum(dot(x, line * 8 + b) << b for b in range(8))
        tag = [column(96 + i, 0) for i in range(16)]
        if tag[:2] != [0xA5, 0x5A] or sum(tag[:15]) & 255 != tag[15] or (tag[3], when[:4]) in seen:
            continue
        seen.add((tag[3], when[:4]))
        words = tag[4] | tag[5] << 8
        raw = [column(i % 128, 1 + i // 128) for i in range(2 * words)]
        yield dict(when=when, setting=tag[2], number=tag[3], words=words, first=tag[6] | tag[7] << 8,
                   ms=tag[8] | tag[9] << 8, dbm=(tag[10] | tag[11] << 8) / 2 - 160, noise=tag[12],
                   before=tag[13], ends=tag[14], samples=[v >> b & 1 for v in raw for b in range(7, -1, -1)])


def crc(data):
    r = 0xFFFF
    for v in data:
        r ^= v
        for _ in range(8):
            r = r >> 1 ^ (0x8408 if r & 1 else 0)
    return r


def frames(levels):
    """The good frames in a line of tones, one a bit."""
    good, bits, frame, ones = [], [], None, 0
    last = None
    for level in levels:
        bit = 1 if level == last else 0
        last = level
        if bit:
            ones += 1
            if frame is not None:
                frame.append(1)
            if ones > 6:
                frame = None
            continue
        if ones == 6:                   # a flag: its zero and six ones are in the frame
            if frame is not None and len(frame) >= 7:
                body = frame[:-7]
                if len(body) >= 144 and len(body) % 8 == 0:
                    data = bytes(sum(body[i + k] << k for k in range(8)) for i in range(0, len(body), 8))
                    if crc(data) == 0xF0B8:
                        good.append(data)
            frame = []
        elif ones != 5 and frame is not None:
            frame.append(0)
        ones = 0
    return good


def fusion(samples, step=2):
    """App/app/aprs.c: each of the two samples of a bit on its own."""
    return [f for phase in range(step) for f in frames(samples[phase::step])]


def runs(samples):
    out = []
    for v in samples:
        if out and out[-1][0] == v:
            out[-1][1] += 1
        else:
            out.append([v, 1])
    return out


def by_runs(samples, step, shift):
    """The length of each tone in bits, one tone being `shift` samples too short and the other too long."""
    levels = []
    for v, n in runs(samples):
        levels += [v] * max(1, round((n + (shift if v else -shift)) / step))
    return frames(levels)


def text(data):
    call = lambda a: "".join(chr(c >> 1) for c in a[:6]).strip() + (f"-{a[6] >> 1 & 15}" if a[6] >> 1 & 15 else "")
    end = next((i for i in range(6, len(data), 7) if data[i] & 1), 13)
    return f"{call(data[7:14])}>{call(data[:7])} {data[end + 3:-2].decode('latin1')}"


if __name__ == "__main__":
    total = collections.defaultdict(collections.Counter)
    for t in transmissions(sys.argv[1]):
        step = SAMPLES[t["setting"]]
        now = fusion(t["samples"], step) if t["setting"] != 1 else []
        best = max((-step / 2 + k * step / 16 for k in range(17)),
                   key=lambda s: (len(by_runs(t["samples"], step, s)), -abs(s))) if t["setting"] != 1 else 0
        other = by_runs(t["samples"], step, best) if t["setting"] != 1 else []
        count = total[NAMES[t["setting"]]]
        count["sent"] += 1
        count["as Fusion"] += bool(now)
        count["by lengths"] += bool(other)
        print(f"{t['number']:3} {NAMES[t['setting']]} {t['ms']:5} ms {t['words']:4} words from {t['first']:5} ms "
              f"{'before' if t['before'] else 'inside'} {t['dbm']:6.1f} dBm noise {t['noise']:2} ends {t['ends']} "
              f"| as Fusion {len(now)} | by lengths {len(other)} ({best:+.2f}) {text((now or other)[0]) if now or other else ''}")
        if "--runs" in sys.argv:
            for v in (0, 1):
                n = collections.Counter(n for w, n in runs(t["samples"]) if w == v)
                print(f"      tone {v}: " + " ".join(f"{k}:{n[k]}" for k in sorted(n)[:34]))
    for name, count in sorted(total.items()):
        print(name, dict(count))
