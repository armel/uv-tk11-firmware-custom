#!/usr/bin/env python3
"""Installs overlay apps in a TK11, lists them or removes them.

Build the supported .app files with ./compile-app.sh in the TK11 project.
For FlashMap and SystemInfo use the TK11 builds. The radio must run Fusion, switched on
normally or in its Apps menu (F, then 7), outside any app.

    tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX
    tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX build/Apps/Snake.app
    tk11/flash/.venv/bin/python tk11/tools/install_app.py -p /dev/cu.usbserial-XXXX --remove Snake

Without any app, lists what is installed. An app of the same name is replaced, and keeps
its settings and its place in the menu. Only the pages of the apps are written, 0x17A000 to
0x1FAFFF: never a page that holds settings of Fusion, nor data that is not ours.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path

from backup_factory import ATTEMPTS, WRONG_SESSION, RadioError, serial
from memory_map import OURS, SECTOR, SECTORS_PER_ANSWER, Survey, progress

# Same values as in App/apps/app_overlay.h
APP_POOL_BASE = 0x17A000
APP_POOL_PAGES = 129
APP_SLOT_COUNT = 96         # the header of an app is in one of the first pages
APP_CODE_OFFSET = 0x1000
APP_MAP_OFFSET = 0x64
APP_MAP_MAX = 64
APP_ASSET_OFFSET = 0x100
APP_ASSET_MAX = 0xF00
APP_OVERLAY_VMA = 0x20000280
APP_OVERLAY_MAX = 0x1000
APP_HDR_VERSION = 2
APP_FLAG_PAGED = 0x1000
APP_FLAG_LOG_SHIFT = 4
APP_FLAG_LOG_MASK = 0x00F0
APP_ABI_MAJOR = 1           # app_api.h
APP_API_LEVEL = 5

HEADER = struct.Struct("<4sHBBIIHH16s16sIIHH")
MAGIC = b"FAP1"
BLOCK = 128
KEEP, REPLACE, PAGES = 0, 1, 2      # what 0x0732 erases

# What an app may ask for. This firmware offers the first six.
CAPABILITIES = {0x01: "the broadcast FM receiver", 0x10: "the exchange of channels", 0x20: "the settings of another app",
                0x80000000: "a TK11", 0x40000000: "read-only access to TK11 layout 2",
                0x20000000: "TK11 system information",
                0x08: "the system information of the UV-K1", 0x40: "the serial port",
                0x80: "direct access to the flash", 0x04: "an earlier exchange of channels"}
OFFERED = 0xE0000031

# Apps of the UV-K1 that use the registers of its chip: APP_K1_CHIP in app_overlay.c
K1_CHIP = ("CW Keyer", "CW Mem", "CW Trainer", "CW USB", "EPIRB 406", "Hell Maze", "Scan 406")
# These start, but have nothing to work on
DEAF = ("ACARS RX", "AF Scope", "AF Spectro", "AIS RX", "Sig Finder", "Sonde",
        "Sonde M10", "Sonde M20", "Sonde MRZ", "Sonde RS41")

STATUS = ("done", "no such page", "no app there", "it needs a newer firmware", "the installation is not complete",
          "sizes out of range", "damaged", "it was compiled for another memory address", "session lost",
          "it needs something this firmware does not have")
SESSION_LOST = 8


def text(data: bytes) -> str:
    return data.split(b"\0")[0].decode("ascii", "replace")


def sectors(size: int) -> int:
    return (size + SECTOR - 1) // SECTOR


class App:
    """An app, from its 64 bytes of header."""

    def __init__(self, header: bytes):
        self.header = header
        (self.magic, self.version_of_header, self.abi, self.api, self.code_size, self.code_crc, self.entry, self.flags,
         name, version, self.address, self.needs, self.asset_size, self.asset_crc) = HEADER.unpack(header)
        self.name, self.version = text(name), text(version)

    def exists(self) -> bool:
        return self.magic == MAGIC and self.version_of_header == APP_HDR_VERSION

    def pages(self) -> int:
        """Pages past the one of the header."""
        return (sectors(self.code_size) + sectors(max(0, self.asset_size - APP_ASSET_MAX))
                + ((self.flags & APP_FLAG_LOG_MASK) >> APP_FLAG_LOG_SHIFT))

    def refusal(self) -> str:
        """Why this firmware would not run it, or nothing."""
        missing = [CAPABILITIES.get(1 << bit, "something unknown") for bit in range(32) if self.needs & ~OFFERED & 1 << bit]
        if self.abi != APP_ABI_MAJOR or not 1 <= self.api <= APP_API_LEVEL:
            return "it needs a newer firmware"
        if self.address != APP_OVERLAY_VMA:
            return "it was compiled for another memory address"
        if missing:
            return "it needs " + " and ".join(missing)
        if self.name in K1_CHIP and not self.needs & 0x80000000:
            return "it uses the registers of the UV-K1's chip"
        return ""


class File(App):
    def __init__(self, path: str):
        data = Path(path).read_bytes()
        if len(data) < HEADER.size or data[:4] != MAGIC:
            raise RadioError(f"{path} is not an app")
        super().__init__(data[:HEADER.size])
        self.code = data[HEADER.size:HEADER.size + self.code_size]
        self.assets = data[HEADER.size + self.code_size:]
        limit = APP_MAP_MAX * SECTOR if self.flags & APP_FLAG_PAGED else APP_OVERLAY_MAX
        if not self.exists():
            raise RadioError(f"{path} was made for an older firmware: compile it again")
        if (len(self.code) != self.code_size or len(self.assets) != self.asset_size or self.code_size > limit
                or zlib.crc32(self.code) != self.code_crc or zlib.crc32(self.assets) & 0xFFFF != self.asset_crc):
            raise RadioError(f"{path} is damaged")
        if self.refusal():
            raise RadioError(f"{self.name} cannot run on this radio: {self.refusal()}")

    def parts(self) -> list:
        """The bytes to write, and where in the app; the header comes last, on its own."""
        return [(APP_CODE_OFFSET, self.code), (APP_ASSET_OFFSET, self.assets[:APP_ASSET_MAX]),
                (APP_CODE_OFFSET + sectors(self.code_size) * SECTOR, self.assets[APP_ASSET_MAX:])]


class Installer(Survey):
    def order(self, command: int, data: bytes, slot: int, timeout: float) -> int | None:
        """Sends one command, returns the status of its answer, or None without any."""
        self.send(command, data)
        for answer in self.receive(command + 1, timeout):
            if len(answer) >= 2 and answer[0] == slot:
                return answer[1]
        return None

    def insist(self, what: str, command: int, make, slot: int, timeout: float) -> None:
        """Commands have a checksum, answers do not: ask again until the answer is clear.
        Doing the same thing twice changes nothing."""
        status = None
        for _ in range(ATTEMPTS):
            status = self.order(command, make(), slot, timeout)
            if status == 0:
                return
            if status == SESSION_LOST:
                self.connect()
        raise RadioError(f"cannot {what}: " + (STATUS[status] if status is not None and status < len(STATUS)
                                              else "no reliable answer, check the cable"))

    def erase(self, slot: int, kind: int) -> None:
        self.insist("erase", 0x0732, lambda: struct.pack("<BBI", slot, kind, self.session), slot, 8.0)

    def write(self, slot: int, offset: int, data: bytes) -> None:
        self.insist("write", 0x0734, lambda: struct.pack("<BxIHI", slot, offset, len(data), self.session) + data, slot, 0.5)

    def put(self, slot: int, offset: int, data: bytes, name: str) -> None:
        """Writes, then reads back. The answer to a write does not say which block it is about:
        when one comes late, it can pass for the answer to the next block, which was lost."""
        for _ in range(ATTEMPTS):
            self.write(slot, offset, data)
            if self.holds(slot, offset, data):
                return
        raise RadioError(f"{name} was not written properly: start again")

    def look(self, slot: int, offset: int, size: int):
        """One answer, true or not: None without any, else its status and its bytes."""
        self.send(0x0760, struct.pack("<BxIHI", slot, offset, size, self.session))
        for data in self.receive(0x0761, 0.5):
            if len(data) >= 8 and data[0] == slot and struct.unpack_from("<I", data, 4)[0] == offset:
                if len(data) == 8 + (0 if data[1] else size):
                    return data[1], data[8:]
        return None

    def glance(self, slot: int, offset: int, size: int) -> bytes:
        """One answer, not checked: for what has a checksum of its own."""
        for _ in range(ATTEMPTS):
            answer = self.look(slot, offset, size)
            if answer and answer[0] == 0:
                return answer[1]
            if answer and answer[0] == WRONG_SESSION:
                self.connect()
            elif answer:
                return b""          # a page out of the map: the radio refuses to read it
        raise RadioError(f"cannot read page {slot}: check the cable")

    def content(self, slot: int, offset: int, size: int) -> bytes:
        """Two identical answers in a row."""
        previous = None
        for _ in range(ATTEMPTS):
            answer = self.look(slot, offset, size)
            if answer is None:
                continue
            if answer != previous:
                previous = answer
                continue
            if answer[0] == 0:
                return answer[1]
            if answer[0] != WRONG_SESSION:
                raise RadioError(f"cannot read page {slot}: {STATUS[answer[0] % len(STATUS)]}")
            self.connect()
            previous = None
        if previous is None and slot == self.first:
            raise RadioError("the radio does not know this command: flash the current build first. "
                             "If it does, leave the app that runs on the radio")
        raise RadioError(f"cannot read page {slot} reliably: check the cable")

    def holds(self, slot: int, offset: int, data: bytes) -> bool:
        """An answer that is right by accident is not to be feared: one is enough."""
        answers = []
        for _ in range(ATTEMPTS):
            answers.append(self.look(slot, offset, len(data)))
            if answers[-1] == (0, data):
                return True
            if answers[-1] and answers[-1][0] == WRONG_SESSION:
                self.connect()
        if not any(answer and answer[0] == 0 for answer in answers):
            raise RadioError("the radio stopped answering, check the cable. Then start again: "
                             "an app is only installed once it is complete")
        return False

    def survey(self) -> None:
        """What each page holds: an app, a part of one, settings, or something unknown."""
        counts = []
        while len(counts) < APP_POOL_PAGES:
            progress(f"Reading the pages: {len(counts) * 100 // APP_POOL_PAGES} %")
            counts += self.ask(APP_POOL_BASE + len(counts) * SECTOR)[:SECTORS_PER_ANSWER]
        counts = self.counts = counts[:APP_POOL_PAGES]
        used = [page for page, count in enumerate(counts) if count and not count & OURS]
        self.settings = {page for page, count in enumerate(counts) if count & OURS}
        self.first = used[0] if used else 0

        self.apps, self.maps, blank_headers = {}, {}, []
        for number, page in enumerate(used):
            if page >= APP_SLOT_COUNT:
                break
            progress(f"Reading the apps: {number * 100 // len(used)} %")
            start = self.content(page, 0, BLOCK)
            app = App(start[:HEADER.size])
            if app.exists():
                self.apps[page] = app
            elif start[:HEADER.size] == b"\xff" * HEADER.size:
                blank_headers.append(page)
            else:
                continue
            self.maps[page] = self.map_of(page)
        progress("")

        parts = {part for page in self.apps for part in self.maps[page] or []}
        # An installation that was interrupted: a page map, but no header yet
        self.unfinished = {page for page in blank_headers if self.maps[page] is not None and page not in parts}
        leftovers = {part for page in self.unfinished for part in self.maps[page]} - parts
        self.unknown = set(used) - set(self.apps) - parts - self.unfinished - leftovers
        self.free = set(range(APP_POOL_PAGES)) - self.settings - self.unknown - set(self.apps) - parts

    def intact(self, slot: int) -> bool:
        """Whole, as the radio checks it when it starts the app: 0x0736 only looks at the header. After
        another flash layout no app is, since their maps give the pages by number."""
        app, pages = self.apps[slot], self.maps[slot]
        code = sectors(app.code_size)
        if pages is None or len(pages) != app.pages() or any(self.counts[page] == 0 for page in pages[:code]):
            return False
        first = min(app.asset_size, APP_ASSET_MAX)
        parts = ((app.code_crc, 0xFFFFFFFF, ((APP_CODE_OFFSET, app.code_size),)),
                 (app.asset_crc, 0xFFFF, ((APP_ASSET_OFFSET, first), (APP_CODE_OFFSET + code * SECTOR, app.asset_size - first))))
        return all(self.sums_to(slot, crc, mask, [(start + offset, min(BLOCK, size - offset)) for start, size in spans
                                            for offset in range(0, size, BLOCK)]) for crc, mask, spans in parts)

    def check_whole(self, name: str) -> None:
        """To be called before the app of this name, if there is one, is removed or replaced: the radio erases the
        pages its map lists. The map of an app from an earlier flash layout is valid, but these pages are other ones
        now. Such a layout always leaves pages that no app lists: without any, nothing needs to be read."""
        slot = self.find(name)
        if slot is None or self.maps[slot] is None or not self.unknown:
            return
        progress(f"Checking {self.apps[slot].name}")
        whole = self.intact(slot)
        progress("")
        if not whole:
            raise RadioError(f"{self.apps[slot].name}, in this radio, is not whole, or comes from an earlier flash layout: the pages\n"
                             "it lists may hold something else. Nothing was changed. Clear what is in the way, then install the apps again:\n"
                             "  tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p PORT --all")

    def sums_to(self, slot: int, crc: int, mask: int, blocks: list) -> bool:
        """The right checksum cannot come by accident; a wrong one is only believed twice."""
        previous = None
        for _ in range(ATTEMPTS):
            data = b"".join(self.glance(slot, offset, size) for offset, size in blocks)
            if zlib.crc32(data) & mask == crc:
                return True
            if data == previous:
                return False
            previous = data
        raise RadioError("cannot read the apps reliably: check the cable")

    def map_of(self, slot: int) -> list | None:
        raw = self.content(slot, APP_MAP_OFFSET, BLOCK) + self.content(slot, APP_MAP_OFFSET + BLOCK, 4)
        checksum, count = struct.unpack_from("<HB", raw)
        if count > APP_MAP_MAX or zlib.crc32(raw[2:4 + 2 * count]) & 0xFFFF != checksum:
            return None
        return [page for page in struct.unpack_from(f"<{count}H", raw, 4) if page < APP_POOL_PAGES]

    def find(self, name: str) -> int | None:
        return next((slot for slot, app in self.apps.items() if app.name.lower() == name.lower()), None)

    def install(self, app: File) -> None:
        slot = self.find(app.name)
        old = self.apps.get(slot)
        free = self.free | ({slot, *(self.maps[slot] or [])} if old else set())
        if slot is None:
            slot = min((page for page in free if page < APP_SLOT_COUNT), default=None)
        # The header on the first free page, the rest on the last ones: the settings of
        # Fusion, when they have to move, take the first ones
        pages = sorted(free - {slot}, reverse=True)[:app.pages()]
        if slot is None or len(pages) < app.pages():
            raise RadioError(f"no room for {app.name}: it takes {4 * (1 + app.pages())} KB, "
                             f"{4 * len(free)} KB are free. Remove an app first")

        title = f"{app.name} {app.version}"
        progress(f"{title}: erasing")
        self.erase(slot, KEEP)
        body = struct.pack(f"<BB{len(pages)}H", len(pages), 0, *pages)
        body = struct.pack("<H", zlib.crc32(body) & 0xFFFF) + body
        for offset in range(0, len(body), BLOCK):
            self.put(slot, APP_MAP_OFFSET + offset, body[offset:offset + BLOCK], app.name)
        self.erase(slot, PAGES)

        blocks = [(start + offset, data[offset:offset + BLOCK]) for start, data in app.parts()
                  for offset in range(0, len(data), BLOCK)]
        for number, (offset, data) in enumerate(blocks):
            progress(f"{title}: writing, {number * 100 // len(blocks)} %")
            self.write(slot, offset, data)
        for number, (offset, data) in enumerate(blocks):
            progress(f"{title}: checking, {number * 100 // len(blocks)} %")
            if not self.holds(slot, offset, data):
                self.put(slot, offset, data, app.name)

        # The header last: until then, the radio does not see any app
        try:
            self.put(slot, 0, app.header, app.name)
        except RadioError:
            self.erase(slot, KEEP)
            raise
        try:
            self.insist("start it", 0x0736, lambda: bytes([slot]), slot, 2.0)
        except RadioError as error:
            self.erase(slot, KEEP)
            if app.needs & 1:
                raise RadioError(f"{app.name} needs the FM radio: ENABLE_FMRADIO is probably off in the preset "
                                 "of this firmware. Nothing was installed.") from None
            if app.needs & 0x20000000:
                raise RadioError(f"{app.name} needs Fusion with TK11 system information. "
                                 f"{error}. Nothing was installed.") from None
            if app.needs & 0x40000000:
                raise RadioError(f"{app.name} needs Fusion with read access to TK11 layout 2. "
                                 f"{error}. Nothing was installed.") from None
            raise RadioError(f"{app.name}: {error}. Nothing was installed.") from None

        progress("")
        print(f"{'Updated' if old else 'Installed'}: {title}, {4 * (1 + len(pages))} KB")
        if app.name == "ACARS RX" and app.needs & 0x80000000:
            print("  ACARS RX configures the TK11 receiver automatically. EXIT restores the VFO settings.")
        elif app.name in DEAF:
            print("  Warning: this app receives constant samples (2048) on the TK11. "
                  "It can open, but live RX audio and decoding are unavailable.")
        elif app.name == "POCSAG RX":
            print("  Requires TK11 firmware with the experimental POCSAG adapter. 1200 baud only.")
        elif app.name in ("ATIS RX", "DSC RX"):
            print("  Requires TK11 firmware with the ATIS and DSC adapter.")
        self.free = free - {slot, *pages}
        self.apps[slot], self.maps[slot] = app, pages
        self.unfinished.discard(slot)

    def remove(self, name: str) -> None:
        slot = self.find(name)
        if slot is None:
            raise RadioError(f"no app is called {name}")
        progress(f"{self.apps[slot].name}: erasing")
        self.erase(slot, REPLACE)
        progress("")
        print(f"Removed: {self.apps[slot].name}")
        self.free |= {slot, *(self.maps[slot] or [])}
        del self.apps[slot], self.maps[slot]

    def show(self) -> None:
        for slot, app in sorted(self.apps.items(), key=lambda item: item[1].name.lower()):
            size = 4 * (1 + len(self.maps[slot] or []))
            problem = app.refusal() or ("" if self.maps[slot] is not None else "damaged: install it again")
            print(f"  {app.name:<16} {app.version:<8} {size:>4} KB" + (f"   does not run: {problem}" if problem else ""))
        print(f"{len(self.apps)} app{'s' * (len(self.apps) != 1)}, {4 * len(self.free)} KB free of {4 * APP_POOL_PAGES}")
        if self.unfinished:
            print("An installation was interrupted: install that app again. Its room is counted as free.")
        if self.settings:
            print(f"{len(self.settings)} pages hold settings of Fusion: left alone")
        if self.unknown:
            print(f"{len(self.unknown)} pages hold data that is not ours: left alone")
            print("If this radio had a firmware with an earlier flash layout, the apps installed then do not run any more.\n"
                  "To clear them, and these pages, then install the apps again:\n"
                  "  tk11/flash/.venv/bin/python tk11/tools/free_sector.py -p PORT --all")


def main() -> int:
    parser = argparse.ArgumentParser(description="Installs overlay apps in a TK11, lists them or removes them.")
    parser.add_argument("-p", "--port", required=True, help="serial port of the cable")
    parser.add_argument("apps", nargs="*", metavar="APP", help=".app files to install, or names with --remove")
    parser.add_argument("--remove", action="store_true", help="remove these apps instead")
    args = parser.parse_args()

    try:
        if args.remove and not args.apps:
            raise RadioError("which app? Give its name after --remove")
        files = [] if args.remove else [File(path) for path in args.apps]    # all of them before any change
        with serial.Serial(args.port, 38400, timeout=0.05) as port:
            radio = Installer(port)
            print(f"Radio: {radio.connect()}")
            radio.check_layout()
            radio.survey()
            for name in args.apps if args.remove else [file.name for file in files]:
                radio.check_whole(name)
            for name in args.apps if args.remove else ():
                radio.remove(name)
            for file in files:
                radio.install(file)
            radio.show()
        return 0
    except KeyboardInterrupt:
        print("\ninstall_app: interrupted. An app is only installed once it is complete: start again", file=sys.stderr)
    except (RadioError, OSError) as error:
        print(f"\ninstall_app: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
