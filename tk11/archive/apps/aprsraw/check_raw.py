"""Without a radio: made-up frames, drawn as aprsraw_app.c does, sent as k5viewer.c does, recorded by screen.py, then read
by read_raw.py. What would lose one frame out of three?

    tk11/flash/.venv/bin/python tk11/archive/apps/aprsraw/check_raw.py
"""
import io, os, random, sys, tempfile, threading
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "../../../tools"), HERE]
import screen, read_raw as rr
random.seed(3)
def frame(i):
    a = lambda s, n, last=0: [ord(c) << 1 for c in s.ljust(6)] + [0x60 | n << 1 | last]
    b = a("APK10P", 0) + a("F4HWN", 7) + a("WIDE1", 1, 1) + [3, 0xF0] + list(f"!4852.00N/00220.00E>Fusion TK11 test {i}".encode())
    c = rr.crc(b) ^ 0xFFFF; return bytes(b + [c & 255, c >> 8])
def line(f, lead=45):
    o, ones, l = [], 0, 0
    o += [0, 1, 1, 1, 1, 1, 1, 0] * lead
    for v in f:
        for k in range(8):
            x = v >> k & 1; o.append(x); ones = ones + 1 if x else 0
            if ones == 5: o.append(0); ones = 0
    o += [0, 1, 1, 1, 1, 1, 1, 0] * 3
    out = []
    for x in o: l ^= 1 - x; out.append(l)
    return out
def sample(bits, step, short, ppm=0):
    """tone 1 `short` bits too short"""
    p = random.random(); n = int(len(bits) * step); out = []
    for k in range(n):
        t = (k + p) / step * (1 + ppm * 1e-6); i = int(t)
        if i >= len(bits): break
        v = bits[i]
        if v and (i + 1 >= len(bits) or not bits[i + 1]) and t - i > 1 - short: v = 0
        out.append(v)
    return out + [random.randrange(2) for _ in range(150)]      # the noise of the last 60 ms
def draw(setting, seq, samples):
    raw = [sum(samples[i + k] << (7 - k) for k in range(8)) for i in range(0, len(samples) - 7, 8)][:896]
    raw = raw[:len(raw) & ~7]; w = len(raw) // 2
    tag = [0xA5, 0x5A, setting, seq, w & 255, w >> 8, 20, 0, 900 & 255, 900 >> 8, 272 & 255, 1, 19, 1, 0]; tag.append(sum(tag) & 255)
    lines = [[0] * 96 + tag + [0] * 16] + [[raw[l * 128 + x] if l * 128 + x < len(raw) else 0 for x in range(128)] for l in range(7)]
    out = b""
    for i in range(128):
        src = lines[i // 16][i % 2 * 64:i % 2 * 64 + 64]; bit = i % 16 // 2
        out += bytes([i]) + bytes(sum((src[j * 8 + k] >> bit & 1) << k for k in range(8)) for j in range(8))
    return b"\xf0\xaa\x55\x02" + len(out).to_bytes(2, "big") + out + b"\n"
class Port:
    def __init__(s, data): s.data = data
    in_waiting = property(lambda s: min(len(s.data), 500))
    def read(s, n):
        d, s.data = s.data[:n], s.data[n:]
        if not s.data: done.set()
        return d
    def write(s, d): pass
for short, ppm in ((0, 0), (.3, 0), (.5, 0), (.67, 0), (.8, 0), (0, 400), (.3, 400), (.3, 1000)):
    sent, stream = [], b""
    for i in range(120):
        step = 2; f = frame(i); sent.append(f)
        stream += draw(0, i + 1, sample(line(f), step, short, ppm))
    done = threading.Event(); f = io.StringIO(); so = sys.stdout; sys.stdout = io.StringIO(); n = screen.record(Port(stream), done, f); sys.stdout = so
    path = os.path.join(tempfile.mkdtemp(), "raw.txt"); open(path, "w").write(f.getvalue())
    T = list(rr.transmissions(path)); now = sum(sent[t["number"] - 1] in rr.fusion(t["samples"]) for t in T)
    lens = sum(any(sent[t["number"] - 1] in rr.by_runs(t["samples"], 2, s / 8) for s in range(-8, 9)) for t in T)
    print(f"tone short by {short:.2f} bit, clock {ppm} ppm off: {len(T)} read of 120, as Fusion {now}, by lengths {lens}")
