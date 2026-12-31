
add_library(App INTERFACE)
target_include_directories(App INTERFACE .)
target_link_libraries(App INTERFACE AP8048_Driver)
target_compile_definitions(App INTERFACE PRINTF_INCLUDE_CONFIG_H)

target_sources(App INTERFACE
    # Drivers of the TK11, behind the interfaces of the UV-K1 ones
    driver/backlight.c
    driver/bk4829.c
    driver/py25q16.c
    driver/keyboard.c
    driver/st7565.c
    driver/system.c
    driver/systick.c
    # Main
    app/action.c
    app/app.c
    app/chFrScanner.c
    app/common.c
    app/dtmf.c
    app/generic.c
    app/main.c
    app/menu.c
    app/scanner.c
    audio.c
    bitmaps.c
    board.c
    dcs.c
    font.c
    frequencies.c
    functions.c
    helper/battery.c
    helper/boot.c
    misc.c
    radio.c
    scheduler.c
    settings.c
    ui/battery.c
    ui/helper.c
    ui/inputbox.c
    ui/main.c
    ui/menu.c
    ui/scanner.c
    ui/status.c
    ui/ui.c
    ui/welcome.c
    "version.c"
    main.c
    external/printf/printf.c
)


macro(enable_feature feature)
    if(${feature})
        target_compile_definitions(App INTERFACE ${feature})
        if(${ARGC} GREATER 1)
            target_sources(App INTERFACE ${ARGN})
        endif()
    endif()
endmacro()

# compile options (see README.md for descriptions)

if(ENABLE_FEAT_F4HWN)
    target_compile_definitions(App INTERFACE 
        "AUTHOR_STRING_1=\"${AUTHOR_STRING_1}\""
        "AUTHOR_STRING_2=\"${AUTHOR_STRING_2}\""
        "VERSION_STRING_1=\"${VERSION_STRING_1}\""
        "VERSION_STRING_2=\"${VERSION_STRING_2}\""
        "DISPLAY_VERSION_STRING_2=\"${DISPLAY_VERSION_STRING_2}\""
        "EDITION_STRING=\"${EDITION_STRING}\""
        ALERT_TOT=10
    )
endif()

target_compile_definitions(App INTERFACE 
    "AUTHOR_STRING=\"${AUTHOR_STRING}\""
    "VERSION_STRING=\"${VERSION_STRING}\""
    "BUILD_COMMIT=\"${BUILD_COMMIT}\""
)

if(NOT SQL_TONE)
    set(SQL_TONE 550) # For SA818, use 600 and python3 sa818.py --port /dev/ttyS2 radio --frequency 434.975 --ctcss 71.9 --tail Open
endif()
target_compile_definitions(App INTERFACE SQL_TONE=${SQL_TONE})

if(ENABLE_UART)
    target_sources(App INTERFACE 
        driver/crc.c
        driver/eeprom_compat.c
    )
endif()

enable_feature(ENABLE_UART
    driver/uart.c
    # driver/aes.c
)

if(ENABLE_UART)
    target_sources(App INTERFACE 
        app/uart.c
    )
endif()

# ---- STOCK QUANSHENG FEATURES ----

# With overlays the app owns the FM screen and keys. Standalone builds
# still need the resident interface when the receiver is enabled.
enable_feature(ENABLE_FMRADIO
    driver/bk1080.c
    app/fm.c
)
if(ENABLE_FMRADIO AND (ENABLE_FMRADIO_EMBEDDED OR NOT ENABLE_FEAT_F4HWN_OVERLAY_APPS))
    target_compile_definitions(App INTERFACE ENABLE_FMRADIO_EMBEDDED)
    target_sources(App INTERFACE ui/fmradio.c)
endif()
enable_feature(ENABLE_NOAA)
enable_feature(ENABLE_VOX)
enable_feature(ENABLE_TX1750)
enable_feature(ENABLE_RX_ONLY)
if(ENABLE_VOX OR ENABLE_TX1750)
    message(FATAL_ERROR "ENABLE_VOX and ENABLE_TX1750 transmit: not on the TK11 yet.")
endif()
if(NOT ENABLE_RX_ONLY AND NOT ENABLE_FEAT_F4HWN_FACTORY_SQUELCH)
    message(FATAL_ERROR "Transmitting needs the factory calibration: ENABLE_FEAT_F4HWN_FACTORY_SQUELCH, or ENABLE_RX_ONLY.")
endif()
enable_feature(ENABLE_DTMF_CALLING)
enable_feature(ENABLE_FLASHLIGHT
    app/flashlight.c
)

# ---- CUSTOM MODS ----

enable_feature(ENABLE_SPECTRUM
    app/spectrum.c
)
enable_feature(ENABLE_BIG_FREQ)
enable_feature(ENABLE_SMALL_BOLD)
enable_feature(ENABLE_CUSTOM_MENU_LAYOUT)
enable_feature(ENABLE_KEEP_MEM_NAME)
enable_feature(ENABLE_WIDE_RX)
enable_feature(ENABLE_F_CAL_MENU)
enable_feature(ENABLE_CTCSS_TAIL_PHASE_SHIFT)
enable_feature(ENABLE_BOOT_BEEPS)
enable_feature(ENABLE_SHOW_CHARGE_LEVEL)
enable_feature(ENABLE_REVERSE_BAT_SYMBOL)
enable_feature(ENABLE_NO_CODE_SCAN_TIMEOUT)
enable_feature(ENABLE_SQUELCH_MORE_SENSITIVE)
enable_feature(ENABLE_FASTER_CHANNEL_SCAN)
enable_feature(ENABLE_RSSI_BAR)
enable_feature(ENABLE_AUDIO_BAR)
enable_feature(ENABLE_FEAT_F4HWN_AUDIO_SCOPE)
enable_feature(ENABLE_COPY_CHAN_TO_VFO)
enable_feature(ENABLE_REDUCE_LOW_MID_TX_POWER)
enable_feature(ENABLE_BYP_RAW_DEMODULATORS)
enable_feature(ENABLE_SCAN_RANGES)

# ---- CONTRIB MODS ----

# Thank you @reppad
enable_feature(ENABLE_EXTRA_UART_CMD)

# ---- F4HWN MODS ----

if(NOT ENABLE_UART AND ENABLE_FEAT_F4HWN_K5VIEWER)
    message(STATUS "Disabling K5Viewer because ENABLE_UART is OFF.")
    set(ENABLE_FEAT_F4HWN_K5VIEWER OFF)
endif()

enable_feature(ENABLE_FEAT_F4HWN)
enable_feature(ENABLE_FEAT_F4HWN_FULL_WATCH)
if(ENABLE_FEAT_F4HWN_FULL_WATCH AND NOT ENABLE_FEAT_F4HWN)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_FULL_WATCH requires ENABLE_FEAT_F4HWN.")
endif()
enable_feature(ENABLE_FEAT_F4HWN_OVERLAY_APPS
    apps/app_overlay.c
    apps/pocsag_rx.c
    driver/bk_fsk.c
    apps/app_menu.c
)
enable_feature(ENABLE_FEAT_F4HWN_OVERLAY_BEAM)
# Receives only, with the modem of the BK4829; its log is written like the pages of the apps
enable_feature(ENABLE_FEAT_F4HWN_APRS
    app/aprs.c
)
if(ENABLE_FEAT_F4HWN_APRS AND NOT ENABLE_FEAT_F4HWN_OVERLAY_APPS)
    message(FATAL_ERROR "APRS requires ENABLE_FEAT_F4HWN_OVERLAY_APPS.")
endif()
if(ENABLE_FEAT_F4HWN_OVERLAY_BEAM AND NOT ENABLE_FEAT_F4HWN_OVERLAY_APPS)
    message(FATAL_ERROR "Overlay Beam service requires ENABLE_FEAT_F4HWN_OVERLAY_APPS.")
endif()
enable_feature(ENABLE_FEAT_F4HWN_K5VIEWER 
    k5viewer.c
)
enable_feature(ENABLE_FEAT_F4HWN_RXTX_LOG
    app/rxtx_log.c
)
if(ENABLE_FEAT_F4HWN_RXTX_LOG AND NOT ENABLE_FEAT_F4HWN_OVERLAY_APPS)
    message(FATAL_ERROR "The RF Log app requires ENABLE_FEAT_F4HWN_OVERLAY_APPS.")
endif()
if(ENABLE_FEAT_F4HWN_RXTX_LOG AND ENABLE_FEAT_F4HWN_K5VIEWER)
    enable_feature(ENABLE_FEAT_F4HWN_RXTX_LOG_K5VIEWER)
endif()
enable_feature(ENABLE_FEAT_F4HWN_SPECTRUM)
enable_feature(ENABLE_FEAT_F4HWN_RX_TX_TIMER)
enable_feature(ENABLE_FEAT_F4HWN_CHARGING_C)
enable_feature(ENABLE_FEAT_F4HWN_SLEEP)
enable_feature(ENABLE_FEAT_F4HWN_RESUME_STATE)
enable_feature(ENABLE_FEAT_F4HWN_NARROWER)
enable_feature(ENABLE_FEAT_F4HWN_INV)
enable_feature(ENABLE_FEAT_F4HWN_CTR)
enable_feature(ENABLE_FEAT_F4HWN_SCAN_PROGRESS)
enable_feature(ENABLE_FEAT_F4HWN_SCAN_FASTER)
enable_feature(ENABLE_FEAT_F4HWN_SCAN_RSSI)
enable_feature(ENABLE_FEAT_F4HWN_SCAN_SUBAUDIBLE)
enable_feature(ENABLE_FEAT_F4HWN_RESCUE_OPS)
enable_feature(ENABLE_FEAT_F4HWN_VOL)
enable_feature(ENABLE_FEAT_F4HWN_AUDIO)
enable_feature(ENABLE_FEAT_F4HWN_RESET_VFO)
enable_feature(ENABLE_FEAT_F4HWN_PMR)
enable_feature(ENABLE_FEAT_F4HWN_GMRS_FRS_MURS)
enable_feature(ENABLE_FEAT_F4HWN_CA)
enable_feature(ENABLE_FEAT_F4HWN_DEBUG)
enable_feature(ENABLE_FEAT_F4HWN_MEM)
enable_feature(ENABLE_FEAT_F4HWN_ACTION_PICKER)

if(ENABLE_FEAT_F4HWN_ACTION_PICKER AND NOT ENABLE_FEAT_F4HWN)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_ACTION_PICKER requires ENABLE_FEAT_F4HWN.")
endif()

enable_feature(ENABLE_FEAT_F4HWN_QRCODE)
enable_feature(ENABLE_FEAT_F4HWN_LOGO)
enable_feature(ENABLE_FEAT_F4HWN_LOGO_SAV)
enable_feature(ENABLE_FEAT_F4HWN_MENU_CAT)
enable_feature(ENABLE_FEAT_F4HWN_SET_FNT
    font_alt.c
)

if(ENABLE_FEAT_F4HWN_SET_FNT AND NOT ENABLE_FEAT_F4HWN)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_SET_FNT requires ENABLE_FEAT_F4HWN.")
endif()

if(ENABLE_FEAT_F4HWN_LOGO_SAV AND NOT ENABLE_FEAT_F4HWN_LOGO)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_LOGO_SAV requires ENABLE_FEAT_F4HWN_LOGO.")
endif()

if(ENABLE_FEAT_F4HWN_MENU_CAT AND NOT ENABLE_FEAT_F4HWN)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_MENU_CAT requires ENABLE_FEAT_F4HWN.")
endif()

# ---- TK11 ----

# Squelch thresholds and band plan of the original firmware
enable_feature(ENABLE_FEAT_F4HWN_FACTORY_SQUELCH
    driver/factory.c
)
# Serial commands: copy of the flash, map of the memories, freeing of an isolated sector
enable_feature(ENABLE_FEAT_F4HWN_FLASH_READ)
enable_feature(ENABLE_FEAT_F4HWN_MEMORY_MAP
    driver/ramprobe.c
)
enable_feature(ENABLE_FEAT_F4HWN_FREE_SECTOR)

# Slots M, 1 to 4: start another firmware (MENU held at power-on), and configs M, 1 to 4
enable_feature(ENABLE_FEAT_F4HWN_MULTIBOOT
    driver/mb_flash.c
    ui/multiboot.c
)
if(ENABLE_FEAT_F4HWN_MULTIBOOT AND NOT ENABLE_FEAT_F4HWN)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_MULTIBOOT requires ENABLE_FEAT_F4HWN (the SetCfg menu, SysInfo badge and multiboot UI all live under ENABLE_FEAT_F4HWN).")
endif()
if(ENABLE_FEAT_F4HWN_MULTIBOOT)
    # The copier runs from the RAM, see mb_ramfunc in it: no LTO, which would mix it with the
    # rest, and no loop turned into a call to memset(). cmake/check_mb_ramfunc.cmake checks it.
    set_source_files_properties(driver/mb_flash.c TARGET_DIRECTORY ${EXE_NAME} PROPERTIES
        COMPILE_OPTIONS "-fno-lto;-fno-tree-loop-distribute-patterns")
endif()
enable_feature(ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG)
if(ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG AND NOT ENABLE_FEAT_F4HWN_MULTIBOOT)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_MULTIBOOT_HOT_CFG requires ENABLE_FEAT_F4HWN_MULTIBOOT.")
endif()
# The copier always is in the memory of the overlay apps here
enable_feature(ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY)
if(ENABLE_FEAT_F4HWN_MULTIBOOT AND NOT ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_MULTIBOOT requires ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY on the TK11.")
endif()
# CpyCfg menu: copy the active config onto another, with a gauge.
enable_feature(ENABLE_FEAT_F4HWN_CPY_CFG)
if(ENABLE_FEAT_F4HWN_CPY_CFG AND NOT ENABLE_FEAT_F4HWN_MULTIBOOT)
    message(FATAL_ERROR "ENABLE_FEAT_F4HWN_CPY_CFG requires ENABLE_FEAT_F4HWN_MULTIBOOT.")
endif()

# Options of the UV-K1 that are not ported: the files are not here, or need what the TK11
# does not have. BEAM, BEACON, FOXHUNT and GAME are overlay apps.
foreach(feature
    ENABLE_USB ENABLE_AIRCOPY ENABLE_AIRCOPY_UART ENABLE_AIRCOPY_FLASH ENABLE_VOICE ENABLE_PWRON_PASSWORD ENABLE_SWD
    ENABLE_FEAT_F4HWN_GAME ENABLE_FEAT_F4HWN_BEAM ENABLE_FEAT_F4HWN_FOXHUNT ENABLE_FEAT_F4HWN_BEACON
    ENABLE_FEAT_F4HWN_EXT_FLASH_RW ENABLE_FEAT_F4HWN_OVERLAY_INFO
    ENABLE_FEAT_F4HWN_FW_ASSETS
)
    if(${feature})
        message(FATAL_ERROR "${feature} is not ported to the TK11.")
    endif()
endforeach()

# ---- DEBUGGING ----

enable_feature(ENABLE_AGC_SHOW_DATA)
enable_feature(ENABLE_UART_RW_BK_REGS)
