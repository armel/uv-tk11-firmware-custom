#!/usr/bin/env python3
import os
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from app_assets import Assets

a = Assets("SYSINFO")
a.text("T_TITLE", "SYSTEM INFO")
a.table("T_SECTION", ["FIRMWARE", "TK11", "MEMORY", "BATTERY",
                      "CHANNELS", "BANDS", "CODE", "WIKI"])
keys = ["EDITION", "VERSION", "BUILD", "TIME", "COMMIT",
        "CPU", "CORE", "CLOCK", "OVERLAY", "UPTIME",
        "PROGRAM", "RAM USED", "RAM FREE", "SPI FLASH", "APP POOL",
        "VOLTAGE", "LEVEL", "TYPE", "CHANNELS", "LISTS", "AM/FM",
        "WIDE/NARROW", "CTCSS/DCS", "HF", "VHF", "UHF", "AERO", "OTHER"]
for i, key in enumerate(keys):
    a.const("K_" + key.replace(" ", "_").replace("/", "_"), i)
a.table("T_KEY", keys)
a.text("T_CPU", "AP8048")
a.text("T_CORE", "Cortex-M3")
a.text("T_CLOCK", "48 MHz")
a.text("T_BATTERY", "2500 mAh")
a.main()
