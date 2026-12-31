#!/usr/bin/env python3
import os
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from app_assets import Assets, cdefine

a = Assets("FLASHMAP")
a.text("T_TITLE", "FLASH MAP")
last = cdefine("app_overlay.h", "APP_POOL_PAGES") - 1
first = cdefine("app_overlay.h", "APP_SLOT_COUNT")
limit = cdefine("../driver/flash_layout.h", "LAYOUT_PROGRAM_SIZE") // 1024
# A run can supply a dynamic label or description in flashmap_app.c.
zones = [
    ("BOOT", "BOOTLOADER", "BOOT", "TK11 bootloader"),
    ("PROGRAM", "PROGRAM", "LIVE", "Running firmware"),
    ("UPDATE", "UNUSED", "ERASE", "Erased on cable update"),
    ("STOCK", "ORIGINAL", "STOCK", "Channels, settings, factory"),
    ("KEEP", "PROTECTED", "KEEP", "Next to factory data"),
    ("DIRECTORY", "DIRECTORY", "DIR", "Locations of settings"),
    ("CAL", "CALIBRATION", "CAL", "Shared calibration"),
    ("LOGO", "BOOT LOGO", "LOGO", "Shared startup bitmap"),
    ("STATE_A", "STATE A", "MB", ""),
    ("STATE_B", "STATE B", "MB", ""),
    ("RF", "RF LOG", "LOG", "RX/TX, 1024 records"),
    ("APRS", "APRS LOG", "LOG", "Received APRS frames"),
    ("WORK", "WORKSPACE", "RSVD", "Reserved for transactions"),
    ("FREE", "FREE", "FREE", "Unallocated flash space"),
    ("SOUND", "STARTUP SOUND", "STOCK", "Original firmware sound"),
    ("SLOT", "", "FW", "Multiboot slot"),
    ("CONFIG", "CONFIG M", "CONF", "Channels and settings"),
    ("APP", "", "APP", "Free or used by another app"),
    ("TAIL", f"POOL {first}-{last}", "APP", "App code, assets and logs"),
    ("JOURNAL", "APP JOURNAL", "APP", "App resume and settings"),
    ("OTHERS", "PROTECTED", "KEEP", "Other firmware + bootloader"),
]
for i, (name, label, kind, desc) in enumerate(zones):
    a.const("ZONE_" + name, i)
    assert len(label) * 7 + len(kind) * 4 <= 115 and len(desc) <= 29
a.table("T_ZONE", [z[1] for z in zones])
a.table("T_TYPE", [z[2] for z in zones])
a.table("T_DESC", [z[3] for z in zones])
a.table("T_HEADER_STATE", ["EMPTY", "NO HEADER", "UNNAMED", "READ ERROR"])
a.table("T_STATE", ["Erased", "Corrupt record", "Read error", "Gen "])
pair = "FWM, CONFIG M"
a.text("T_LIVE_PAIR", pair)
a.const("LIVE_PAIR_FW", pair.index("FW") + 2)
a.const("LIVE_PAIR_CFG", pair.index("CONFIG ") + 7)
a.text("T_FW_MAX", f"/{limit} KB")
a.table("T_UNIT", [" code", " assets"])
a.table("T_DUMP_MODE", ["HEX", "TEXT"])
a.u8("BMP_F", [0x3e, 0x7f, 0x41, 0x75, 0x75, 0x75, 0x7d, 0x7f, 0x3e])
a.main()
