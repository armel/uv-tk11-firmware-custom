# Checks, after linking, the code of App/driver/mb_flash.c that replaces the program: it is copied
# to the RAM, and must not depend on the program it erases.
#
#  - No relocation in its object file: it names nothing outside of its section, neither a
#    function nor a constant, and works at any address. What it calls through a register can then
#    only be an address written in the source: the ROM of the AP8048.
#  - No direct branch leaves it.
#  - It has room, with its data, in the memory of the overlay apps: see mb_load_copier().

foreach(required OBJDUMP ELF OBJECT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "check_mb_ramfunc: missing -D${required}=...")
    endif()
endforeach()

function(run output)
    execute_process(COMMAND "${OBJDUMP}" ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE text ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "check_mb_ramfunc: objdump failed (${result}):\n${error}")
    endif()
    set(${output} "${text}" PARENT_SCOPE)
endfunction()

run(headers -h "${ELF}")
if(NOT headers MATCHES "[ \t]mb_ramfunc[ \t]+([0-9A-Fa-f]+)[ \t]+([0-9A-Fa-f]+)")
    message(FATAL_ERROR "check_mb_ramfunc: no section mb_ramfunc in ${ELF}")
endif()
math(EXPR size "0x${CMAKE_MATCH_1}")
math(EXPR start "0x${CMAKE_MATCH_2}")
math(EXPR end "${start} + ${size}")
if(size EQUAL 0 OR size GREATER 2048)
    message(FATAL_ERROR "check_mb_ramfunc: unexpected size of the copier: ${size} bytes")
endif()

run(relocations -r -j mb_ramfunc "${OBJECT}")
if(relocations MATCHES "R_ARM_")
    message(FATAL_ERROR "check_mb_ramfunc: the copier refers to something outside of it:\n${relocations}")
endif()

run(code --no-show-raw-insn -d -j mb_ramfunc "${ELF}")
string(REPLACE "\n" ";" lines "${code}")
set(branches 0)
foreach(line IN LISTS lines)
    # Direct ones: the target is the last number before the optional <symbol>
    if(line MATCHES "^[ \t]*[0-9a-f]+:[ \t]+(b|bl|beq|bne|bcs|bcc|bhs|blo|bmi|bpl|bvs|bvc|bhi|bls|bge|blt|bgt|ble|cbz|cbnz)(\\.[nw])?[ \t]+(r[0-9]+,[ \t]*)?([0-9a-f]+)[ \t]*(<.*>)?[ \t]*$")
        math(EXPR target "0x${CMAKE_MATCH_4}")
        math(EXPR branches "${branches} + 1")
        if(target LESS start OR NOT target LESS end)
            message(FATAL_ERROR "check_mb_ramfunc: a branch leaves the copier:\n${line}")
        endif()
    endif()
endforeach()
if(branches EQUAL 0)
    message(FATAL_ERROR "check_mb_ramfunc: no branch found, objdump must have changed its output")
endif()

message(STATUS "Multiboot copier: ${size} bytes, on its own (${branches} branches)")
