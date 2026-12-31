/* Memory of the program on the Quansheng TK11 (AP8048), started by its bootloader. */
ENTRY(Reset_Handler)

MEMORY
{
    /* The bootloader accepts 480 KB, but the image must fit in a multiboot slot:
       LAYOUT_PROGRAM_SIZE in App/driver/flash_layout.h. */
    FLASH (rx)  : ORIGIN = 0x00008000, LENGTH = 188K
    /* Of 128 KB, which all passed tk11/tools/memory_map.py on a TK11. A stack at the very
       top of the first 64 KB is said to crash at start-up, not explained so far: keep it
       at the bottom. */
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 32K
}

/* Read by the "memory usage" screen (ui/welcome.c). There is no heap. */
_Min_Heap_Size  = 0;
_Min_Stack_Size = 0x2000;

SECTIONS
{
    /* The registers of the chip, for driver.a: made from it by its CMakeLists.txt */
    INCLUDE registers.ld

    .vectors      : { KEEP(*(.vectors)) }      > FLASH
    .image_header : { KEEP(*(.image_header)) } > FLASH

    .text :
    {
        KEEP(*(.text.Reset_Handler))
        KEEP(*(.layout_mark))       /* App/version.c, read by the tools */
        *(.text .text.* .rodata .rodata.*)
        /* driver.a: the names that the ARM compiler gives to functions and constants */
        *(i.* .emb_text .rev16_text .revsh_text .driver.isr .constdata .constdata.*)
        . = ALIGN(4);
        *(.CACHE.4KBMEM)            /* __udelay() */
        *(.ARM.exidx* .ARM.extab*)
        . = ALIGN(4);
    } > FLASH

    /* App/driver/mb_flash.c: copied to the memory of the overlay apps before it runs. The
       linker gives its limits, __start_mb_ramfunc and __stop_mb_ramfunc. */
    mb_ramfunc : ALIGN(4)
    {
        *(mb_ramfunc)
        . = ALIGN(4);
    } > FLASH

    /* The memory of the overlay apps, where the UV-K1 has it, for its apps to run here
       too: APP_OVERLAY_VMA in App/apps/app_overlay.h. The loader is its only user. */
    .app_overlay 0x20000280 (NOLOAD) :
    {
        _app_overlay = .;
        KEEP(*(.app_overlay))
        . = 0x1000;
    } > RAM

    /* The stack comes before the variables and grows down, through the memory of the apps
       then to 0x20000000: an overflow ends in a fault, and never reaches the variables. */
    .stack (NOLOAD) :
    {
        . = ALIGN(8);
        _stack_bottom = .;
        . = . + _Min_Stack_Size;
        _stack_top = .;
    } > RAM

    .data :
    {
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH
    _sidata = LOADADDR(.data);

    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        _sbss = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM

    _end = .;

    _eflash_used = _sidata + SIZEOF(.data);
}

ASSERT(ADDR(.stack) == 0x20001280, "the memory of the apps must be 4 KB at 0x20000280")
ASSERT(ADDR(.image_header) == ORIGIN(FLASH) + 0x80, "image header must start at 0x80")
ASSERT(ADDR(.text) == ORIGIN(FLASH) + 0x100, "code must start at 0x100")
