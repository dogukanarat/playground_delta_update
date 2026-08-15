cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(playground_patch_update LANGUAGES C)

target_sources(app PRIVATE
    src/main.c
    src/delta/zpatch.c
)

# The flash-backed glue is separated from the format core so the core can be
# unit-tested on the host with plain buffers (see tests/zpatch).
target_sources_ifdef(CONFIG_ZPATCH_FLASH app PRIVATE
    src/delta/zpatch_flash.c
)

target_include_directories(app PRIVATE src)
