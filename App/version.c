#include "driver/flash_layout.h"

#ifdef VERSION_STRING
    #define VER     " "VERSION_STRING
#else
    #define VER     ""
#endif

#ifdef ENABLE_FEAT_F4HWN
    const char Version[]         = AUTHOR_STRING_2 " " VERSION_STRING_2;
    const char DisplayVersion[]  = AUTHOR_STRING_2 " " DISPLAY_VERSION_STRING_2;
    const char Edition[]         = EDITION_STRING;
    const char BuildDate[]       = __DATE__;
    const char BuildTime[]       = __TIME__;
    const char BuildCommit[]     = BUILD_COMMIT;
#else
    const char Version[]      = AUTHOR_STRING VER;
#endif

/* Nothing here uses it: the tools look for it in the image. Kept by Core/ap8048.ld. */
__attribute__((used, section(".layout_mark"))) const char LayoutMark[] = LAYOUT_MARK;

const char UART_Version[] = "UV-K5 Firmware, " AUTHOR_STRING VER "\r\n";
