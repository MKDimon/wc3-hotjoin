cmake_minimum_required(VERSION 3.15)
project(wc3_hotjoin C)

# We target 32-bit x86 (Warcraft 3 1.26a is 32-bit)
# Build with: cmake -A Win32 -B build && cmake --build build

set(CMAKE_C_STANDARD 11)

# Disable CRT security warnings for old-style functions
add_definitions(-D_CRT_SECURE_NO_WARNINGS -DWIN32_LEAN_AND_MEAN)

add_library(hotjoin SHARED
    src/dllmain.c
    src/hotjoin.c
    src/natives.c
    src/network.c
    src/storm.c
    src/packets.c
    src/inject.c
    src/broadcast.c
    src/lobby_sim.c
    src/native_hook.c
    src/udp_inject.c
    src/udp_sniff.c
    src/storm_hook.c
    src/tcp_sniff.c
    src/game_net.c
    src/diagnostics.c
    src/hotjoin.def
)

target_include_directories(hotjoin PRIVATE src)
target_link_libraries(hotjoin ws2_32)

# Output directly as hotjoin.dll (can be renamed to hotjoin.mix for auto-load)
set_target_properties(hotjoin PROPERTIES
    OUTPUT_NAME "hotjoin"
    PREFIX ""
    SUFFIX ".dll"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Post-build: also create a .mix copy for convenience
add_custom_command(TARGET hotjoin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
        "$<TARGET_FILE:hotjoin>"
        "${CMAKE_BINARY_DIR}/bin/hotjoin.mix"
    COMMENT "Creating hotjoin.mix copy for WC3 auto-load"
)
