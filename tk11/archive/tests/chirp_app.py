"""Loads CHIRP's modules from the installed application, to run a driver the way CHIRP does.

CHIRP.app is a frozen Python program: its modules are inside the executable, compiled for one
version of Python. A test that needs them stops cleanly when they cannot be used."""

import builtins
import importlib.abc
import importlib.util
import marshal
import struct
import sys
import types
import zlib
from pathlib import Path

APP = Path("/Applications/CHIRP.app/Contents")


class Unavailable(Exception):
    pass


class Finder(importlib.abc.MetaPathFinder, importlib.abc.Loader):
    """Finds modules in the archive that PyInstaller adds to the executable."""

    def __init__(self):
        try:
            data = (APP / "MacOS/chirpwx").read_bytes()
        except OSError:
            raise Unavailable(f"CHIRP is not installed in {APP.parent}")
        cookie = data.rfind(b"MEI\014\013\012\013\016")
        _, size, toc, length, _, _ = struct.unpack("!8sIIII64s", data[cookie:cookie + 88])
        base = cookie + 88 - size
        entry, self.archive = base + toc, b""
        while entry < base + toc + length:
            step, offset, packed, _, _, kind = struct.unpack("!IIIIBc", data[entry:entry + 18])
            if kind == b"z":
                self.archive = data[base + offset:base + offset + packed]
            entry += step
        if self.archive[4:8] != importlib.util.MAGIC_NUMBER:
            raise Unavailable("this CHIRP was made for another version of Python")
        self.modules = dict(marshal.loads(self.archive[struct.unpack("!I", self.archive[8:12])[0]:]))

    def find_spec(self, name, path=None, target=None):
        if name not in self.modules:
            return None
        package = self.modules[name][0] in (1, 3)
        spec = importlib.util.spec_from_loader(name, self, is_package=package)
        spec.origin = str(APP / "Resources" / name.replace(".", "/")) + ("/__init__.py" if package else ".py")
        spec.has_location = True
        return spec

    def create_module(self, spec):
        return None

    def exec_module(self, module):
        module.__file__ = module.__spec__.origin
        kind, offset, length = self.modules[module.__name__]
        if kind != 3:
            exec(marshal.loads(zlib.decompress(self.archive[offset:offset + length])), module.__dict__)


def start() -> None:
    """Makes "import chirp" work. The windows of CHIRP are replaced by a user who always says yes."""
    sys.meta_path.append(Finder())
    wx = types.ModuleType("wx")
    wx.OK, wx.CANCEL, wx.CANCEL_DEFAULT, wx.ICON_WARNING = 4, 16, 32, 256
    wx.MessageBox = lambda *args: wx.OK
    sys.modules["wx"] = wx
    builtins._ = lambda text: text                      # the translations


def load_driver(path: Path):
    """As the menu "Load module" does."""
    from chirp import directory
    directory.enable_reregistrations()
    spec = importlib.util.spec_from_file_location(f"chirp.loaded.{path.stem}", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module
