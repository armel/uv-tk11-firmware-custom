#!/usr/bin/env python3
"""UV Studio, as it is, in a browser, with a simulated TK11 (sources/radio.c) at the end of its serial port.

    tk11/flash/.venv/bin/python tk11/archive/tests/uvstudio_bench.py

Needs Docker, as test_slots.py, and UV Studio in ../armel.github.io. Two radios, each with its page:

    http://localhost:8141/uvstudio/index.html    a new one: nothing of Fusion but the program, just flashed
    http://localhost:8142/uvstudio/index.html    one that had the earlier flash layout, with its slots and an app

Nothing leaves the computer for the counter of flashes. In the page, `asked` has the questions, there should be none,
and `saved` the files. /official is the Quansheng file of tk11/archive/firmware/, for a factory restore. Then http://localhost:8141/end switches the radio off, says what its flash
holds, and starts each slot from its menu."""
import http.server
import json
import os
import sys
import threading
import time
import urllib.parse
from pathlib import Path

sys.dont_write_bytecode = True
import test_multiboot as mb
import test_slots as ts
from common import ROOT as F
from emulator import Cable, build

U, S = F.parent / "armel.github.io", 4096


def earlier():
    f = bytearray(mb.settings_at(mb.first_start(mb.last_dump("flash"), mb.WORK), 0x164000))
    for at, data in [(0x0B3000, b"FMP4" + bytes(24)), *((0x0D3000 + n * 0x1D000 + at, b"FMB1 slot") for n in range(5) for at in (0, 0x1000, 0x12000)),
                     (0x16F000 + 0xA160, b"v8.0.0"), *ts.app(0x19B000, 95)]:
        f[at:at + len(data)] = data
    return bytes(f)
STUB = """<script>(() => {
  const post = async bytes => { await fetch('/serial/write', { method: 'POST', body: bytes }); };
  let open = false;
  const port = { getInfo: () => ({}), setSignals: async () => {}, getSignals: async () => ({}), addEventListener() {}, removeEventListener() {},
    async open() { open = true; await fetch('/serial/flush');
      this.readable = new ReadableStream({ async pull(c) { while (open) { const r = await fetch('/serial/read'); const b = new Uint8Array(await r.arrayBuffer()); if (b.length) { c.enqueue(b); return; } } c.close(); }, cancel() { open = false; } });
      this.writable = new WritableStream({ write: post }); },
    async close() { open = false; this.readable = this.writable = null; } };
  Object.defineProperty(navigator, 'serial', { configurable: true, value: { requestPort: async () => port, getPorts: async () => [], addEventListener() {}, removeEventListener() {} } });
  window.asked = []; window.saved = [];
  window.confirm = text => { window.asked.push(text); return true; };
  const click = HTMLAnchorElement.prototype.click;
  HTMLAnchorElement.prototype.click = function () { if (this.download) window.saved.push(this.download); else click.call(this); };
})();</script>"""
class Bench:
    def __init__(self, name, flash, port):
        self.radio = mb.Radio(mb.install(flash, mb.FIRST, False), False); self.name, self.factory = name, flash
        self.radio.on(); self.radio.runs(mb.FIRST, 0)
        self.started = self.radio.flash
        print(name, "after the first start, changed:", mb.changed(mb.install(flash, mb.FIRST, False), self.started), flush=True)
        self.cable = Cable(mb.WORK, self.started, name, restarts=True); self.fd = os.open(self.cable.port, os.O_RDWR | os.O_NOCTTY)
        self.data, self.lock = bytearray(), threading.Condition()
        threading.Thread(target=self.listen, daemon=True).start()
        bench = self
        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, *a): pass
            def out(self, body, kind="application/octet-stream", code=200):
                self.send_response(code); self.send_header("Content-Type", kind); self.send_header("Content-Length", str(len(body))); self.send_header("Cache-Control", "no-store"); self.end_headers(); self.wfile.write(body)
            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                while body: body = body[os.write(bench.fd, body):]
                self.out(b"")
            def do_GET(self):
                path = urllib.parse.urlparse(self.path).path
                if path == "/serial/read":
                    with bench.lock:
                        if not bench.data: bench.lock.wait(0.5)
                        body = bytes(bench.data); bench.data.clear()
                    return self.out(body)
                if path == "/serial/flush":
                    with bench.lock: bench.data.clear()
                    return self.out(b"")
                if path == "/end": return self.out(json.dumps(bench.end(), indent=1).encode(), "application/json")
                if path == "/official": return self.out(max((F / "tk11/archive/firmware").glob("tk11_v*_eng.bin")).read_bytes())
                if path.startswith("/build/"): return self.out((F / path[1:]).read_bytes())
                file = (U / path.lstrip("/")).resolve()
                if path.endswith("studio-flash-counter.js"): return self.out(b"", "text/javascript")
                if not file.is_relative_to(U) or not file.is_file(): return self.out(b"", "text/plain", 404)
                body = file.read_bytes(); kind = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml", ".png": "image/png", ".json": "application/json"}.get(file.suffix, "application/octet-stream")
                if path.endswith("uvstudio/index.html"): body = body.replace(b"<head>", b"<head>" + STUB.encode(), 1)
                self.out(body, kind)
        threading.Thread(target=http.server.ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever, daemon=True).start()
        print(name, "ready on", port, flush=True)
    def listen(self):
        while data := os.read(self.fd, 4096):
            with self.lock: self.data += data; self.lock.notify()
    def end(self):
        """Switched off: what is in the flash, then each slot is started from the radio's menu."""
        after = self.cable.unplug(); image = (F / "build/Fusion/f4hwn.fusion.bin").read_bytes(); told = {"exit": self.cable.code, "restarts": self.cable.starts - 1, "changed": sorted(mb.changed(self.started, after))}
        for n in (1, 2):
            h = after[mb.slot(n):mb.slot(n) + 64]
            told[f"slot {n}"] = {"header": h[:4].decode("latin1"), "image is the file": after[mb.slot(n) + S:mb.slot(n) + S + len(image)] == image, "rest blank": set(after[mb.slot(n) + S + len(image):mb.slot(n + 1)]) <= {255}}
        self.radio.flash = after
        for n in (1, 2):        # the menu opens on the slot that runs: false when slot M is empty
            if told[f"slot {n}"]["image is the file"]:
                case = self.radio.copy(after); run = case.choose(n)
                told[f"slot {n}"]["started from the radio"] = run.code == mb.RESTARTED and case.flash[mb.PROGRAM:mb.PROGRAM + len(image)] == image
        told["apps"] = {hex(a): after[a + 20:a + 36].split(b"\0")[0].decode("latin1") for a in range(0x17A000, 0x1FB000, S) if after[a:a + 4] == b"FAP1"}
        # A channel of config M: gone at the next start of Fusion after a factory restore, and only then
        channel = lambda flash: mb.directory(flash)[1][1] * S       # its first sector, wherever it is
        mark = bytearray(after); mark[channel(after):channel(after) + 16] = bytes(range(1, 17)); case = self.radio.copy(bytes(mark)); case.on()
        told["channels forgotten at the next start"] = case.flash[channel(case.flash):channel(case.flash) + 16] != bytes(range(1, 17))
        told["original logo in its place"] = after[mb.LOGO:mb.LOGO + S] == ts.new_flash()[mb.LOGO:mb.LOGO + S]
        told["stock data untouched"] = all(after[a:b] == self.factory[a:b] for a, b in ((0x80000, 0xB0000), (0xC5000, 0xC9000), (0x1FC000, 0x200000)))
        return told
build(mb.WORK)
benches = [Bench("new", ts.new_flash(), 8141), Bench("earlier", earlier(), 8142)]
print("Both ready. Ctrl+C to stop", flush=True)
try:
    time.sleep(3000)
except KeyboardInterrupt:
    pass
