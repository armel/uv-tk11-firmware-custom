
add_library(CMSIS INTERFACE)
# ARM's own headers: their warnings are not ours
target_include_directories(CMSIS SYSTEM INTERFACE Include)
