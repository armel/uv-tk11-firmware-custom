
add_library(Core INTERFACE)
target_include_directories(Core INTERFACE Inc)
target_link_libraries(Core INTERFACE AP8048_Driver)

target_sources(Core INTERFACE
    startup_ap8048.s
    Src/ramprobe.S
    Src/appcall.S
)

target_link_options(Core INTERFACE "-T" "${CMAKE_CURRENT_SOURCE_DIR}/ap8048.ld" "-L${CMAKE_BINARY_DIR}")
set_target_properties(${EXE_NAME} PROPERTIES
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ap8048.ld;${CMAKE_BINARY_DIR}/registers.ld"
)
