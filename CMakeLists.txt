cmake_minimum_required(VERSION 3.22)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

set(CMAKE_PROJECT_NAME f4hwn)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

enable_language(C ASM)

option(DEV "Prepare the rolling Fusion development firmware" OFF)

find_package(Git QUIET)
set(BUILD_COMMIT "nogit")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE BUILD_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT BUILD_COMMIT)
        set(BUILD_COMMIT "nogit")
    endif()
endif()

if(ENABLE_FEAT_F4HWN)
    if(NOT AUTHOR_STRING_1)
        set(AUTHOR_STRING_1 "EGZUMER")
    endif()
    if(NOT AUTHOR_STRING_2)
        set(AUTHOR_STRING_2 "F4HWN")
    endif()
    if(NOT VERSION_STRING_1)
        set(VERSION_STRING_1 "v0.22")
    endif()
    if(NOT VERSION_STRING_2)
        set(VERSION_STRING_2 "v4.2")
    endif()
    if(NOT EDITION_STRING)
        set(EDITION_STRING "Custom")
    endif()
    if(NOT AUTHOR_STRING)
        set(AUTHOR_STRING "${AUTHOR_STRING_1}+${AUTHOR_STRING_2}")
    endif()
    if(NOT VERSION_STRING)
        set(VERSION_STRING ${VERSION_STRING_2})
    endif()
else()
    if(NOT AUTHOR_STRING)
        set(AUTHOR_STRING "EGZUMER")
    endif()
    if(NOT VERSION_STRING)
        set(VERSION_STRING "NOGIT")
    endif()
endif()

if(TARGET)
    set(EXE_NAME ${TARGET})
else()
    set(EXE_NAME "firmware")
endif()

if(DEV)
    if(NOT "${TARGET}" STREQUAL "f4hwn.fusion")
        message(FATAL_ERROR "DEV is only supported for the Fusion target")
    endif()
    set(DISPLAY_VERSION_STRING_2 "${VERSION_STRING_2} Dev")
else()
    set(DISPLAY_VERSION_STRING_2 "${VERSION_STRING_2}")
endif()

message("EXE_NAME = " ${EXE_NAME})
message("Development build = " ${DEV})

add_executable(${EXE_NAME})

add_subdirectory(Drivers)
add_subdirectory(Core)
add_subdirectory(App)

target_link_libraries(${EXE_NAME} Core App)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(PRINTF_FORMAT_CHECK_ARGS
    --source-root "${CMAKE_SOURCE_DIR}/App"
)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND PRINTF_FORMAT_CHECK_ARGS --define DEBUG)
endif()
add_custom_target(check_printf_formats
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
            ${PRINTF_FORMAT_CHECK_ARGS}
    DEPENDS "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
    COMMENT "Validating minimal printf formats"
    VERBATIM
)
add_dependencies(${EXE_NAME} check_printf_formats)

target_compile_definitions(${EXE_NAME} PRIVATE $<$<CONFIG:Debug>:DEBUG>)
target_link_libraries(${EXE_NAME} ${TOOLCHAIN_LINK_LIBRARIES})
target_link_options(${EXE_NAME} PRIVATE -nostartfiles)

if(ENABLE_LTO)
    # LTO runs at link time: the link step needs -flto too, or GCC falls back
    # to an implicit, serial LTO driven by the link-line options only.
    target_compile_options(${EXE_NAME} PRIVATE -flto=auto)
    # One section per variable there would keep GCC from addressing neighbouring variables
    # from a common base: the image would be 2.8 KB bigger.
    target_link_options(${EXE_NAME} PRIVATE -flto=auto -fno-data-sections -fno-function-sections)
endif()

# Generate map file
target_link_options(${EXE_NAME} PRIVATE "-Wl,-Map=${EXE_NAME}.map")

# Add the map file to the list of files to be removed with 'clean' target
set_target_properties(${EXE_NAME} PROPERTIES ADDITIONAL_CLEAN_FILES ${EXE_NAME}.map)

# Force linker to ignore RWX segment warning even if cache exists
target_link_options(${EXE_NAME} PRIVATE -Wl,--no-warn-rwx-segment)

# -----------------------------------
#  Post build processing
#

# Generate .bin file, checked before anybody flashes it: the bootloader reads a header in it
add_custom_command(
    TARGET ${EXE_NAME}
    POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary ${EXE_NAME}.elf ${EXE_NAME}.bin.tmp
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/cmake/check_image.py" ${EXE_NAME}.bin.tmp
    COMMAND ${CMAKE_COMMAND} -E rename ${EXE_NAME}.bin.tmp ${EXE_NAME}.bin
    COMMENT "Generating .bin file"
    VERBATIM
)

# The code that replaces the program must not depend on it
if(ENABLE_FEAT_F4HWN_MULTIBOOT)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                "-DOBJDUMP=${CMAKE_OBJDUMP}"
                "-DELF=$<TARGET_FILE:${EXE_NAME}>"
                "-DOBJECT=$<FILTER:$<TARGET_OBJECTS:${EXE_NAME}>,INCLUDE,mb_flash>"
                -P "${CMAKE_SOURCE_DIR}/cmake/check_mb_ramfunc.cmake"
        COMMENT "Checking the multiboot copier"
        VERBATIM
    )
endif()

if(DEV)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_BINARY_DIR}/${EXE_NAME}.bin"
                "${CMAKE_SOURCE_DIR}/archive/f4hwn.fusion.development.bin"
        COMMENT "Preparing archive/f4hwn.fusion.development.bin"
    )
endif()

# Generate .hex file
add_custom_command(
    TARGET ${EXE_NAME}
    POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex ${EXE_NAME}.elf ${EXE_NAME}.hex
    COMMENT "Generating .hex file"
)
