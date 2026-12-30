
# driver.a: MVSilicon's library, built with the ARM compiler
add_library(AP8048_Driver INTERFACE)
target_link_libraries(AP8048_Driver INTERFACE CMSIS "${CMAKE_CURRENT_SOURCE_DIR}/driver.a")

# It reaches the registers of the chip through variables, each in a section named after its
# address. Core/ap8048.ld includes this list, which puts them there: anywhere else, the
# library would write to the RAM.
execute_process(
    COMMAND ${CMAKE_OBJDUMP} -h -w "${CMAKE_CURRENT_SOURCE_DIR}/driver.a"
    OUTPUT_VARIABLE SECTIONS
    COMMAND_ERROR_IS_FATAL ANY
)
string(REGEX MATCHALL "[.]ARM[.]__AT_0x[0-9A-Fa-f]+" REGISTERS "${SECTIONS}")
list(REMOVE_DUPLICATES REGISTERS)
list(SORT REGISTERS)
if(NOT REGISTERS)
    message(FATAL_ERROR "No register found in driver.a")
endif()
set(SCRIPT "/* Made from driver.a by Drivers/AP8048_Driver/CMakeLists.txt */\n")
foreach(REGISTER IN LISTS REGISTERS)
    string(REPLACE ".ARM.__AT_" "" ADDRESS "${REGISTER}")
    string(APPEND SCRIPT "${REGISTER} ${ADDRESS} (NOLOAD) : { *(${REGISTER}) }\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/registers.ld" "${SCRIPT}")
