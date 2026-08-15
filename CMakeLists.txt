cmake_minimum_required(VERSION 3.20.0)

# The delta library lives in this repository but is consumed as a Zephyr
# module. This must come *before* find_package(Zephyr): the module list is read
# during Zephyr's own configure step, and appending afterwards is silently
# ignored.
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/lib/delta_update)

# Sysbuild pre-defines DTC_OVERLAY_FILE for each image, which switches off
# Zephyr's auto-discovery of boards/<board>.overlay. Without this the
# application silently builds against the board's *default* partition table and
# the staging partition simply is not there - surfacing as
# "DT_N_NODELABEL_delta_partition_PARTITION_ID undeclared" from deep inside
# flash_map.h, which says nothing about devicetree or overlays.
#
# EXTRA_DTC_OVERLAY_FILE is always appended, so inject explicitly. Guarded on
# SYSBUILD, which sysbuild passes at configure time, so that non-sysbuild builds
# - where auto-discovery still works - do not apply the same overlay twice and
# trip over the /delete-node/ running against an already-deleted node.
#
# Do not guard on DTC_OVERLAY_FILE instead: Zephyr's own boilerplate declares
# that cache entry later, so it is not yet defined here and the test never fires.
#
# BOARD is likewise still empty at this point under sysbuild - it arrives when
# the boilerplate loads SYSBUILD_CACHE, which happens inside find_package(Zephyr)
# below. So read the board straight out of that cache file rather than waiting
# for a variable that does not exist yet. Getting this wrong is silent: an empty
# BOARD builds a path to "boards/.overlay", which does not exist, and the whole
# block is skipped without a word.
if(SYSBUILD)
    set(delta_board "${BOARD}")

    if(NOT delta_board AND EXISTS "${SYSBUILD_CACHE}")
        file(STRINGS "${SYSBUILD_CACHE}" delta_board_line REGEX "^BOARD:STRING=")
        string(REGEX REPLACE "^BOARD:STRING=" "" delta_board "${delta_board_line}")
    endif()

    # Strip hardware-model qualifiers: esp32s3_devkitc/esp32s3/procpu -> esp32s3_devkitc
    string(REGEX REPLACE "/.*" "" delta_board_base "${delta_board}")
    set(delta_overlay "${CMAKE_CURRENT_SOURCE_DIR}/boards/${delta_board_base}.overlay")

    if(EXISTS "${delta_overlay}")
        set(EXTRA_DTC_OVERLAY_FILE "${delta_overlay}"
            CACHE STRING "Application board overlay" FORCE)
        message(STATUS "delta: injected board overlay ${delta_overlay}")
    else()
        message(WARNING
            "delta: no board overlay at ${delta_overlay}. Without a "
            "delta_partition nodelabel the build fails inside flash_map.h.")
    endif()

    # Sysbuild suppresses boards/<board>.conf discovery for the same reason it
    # suppresses the overlay. This one fails *silently*: the build succeeds and
    # simply omits whatever the board conf enabled. That is how an esp32s3 image
    # ended up built with no Wi-Fi, no CoAP and no delta_fetch.c, while
    # reporting success.
    set(delta_conf "${CMAKE_CURRENT_SOURCE_DIR}/boards/${delta_board_base}.conf")

    if(EXISTS "${delta_conf}")
        set(EXTRA_CONF_FILE "${delta_conf}"
            CACHE STRING "Application board config" FORCE)
        message(STATUS "delta: injected board config ${delta_conf}")
    endif()
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(playground_delta_update LANGUAGES C)

# Demo application only. The library reaches the app through its module include
# path (<delta_update/delta_update.h>), never through a relative path into lib/ - if a source
# file here ever needs "../lib/delta_update/...", the module wiring has broken.
target_sources(app PRIVATE
    src/main.c
    src/demo_shell.c
)

# CoAP transport. One of several possible answers to "where does a delta come
# from"; the library does not care, which is why this is optional here rather
# than a dependency of the applier.
target_sources_ifdef(CONFIG_APP_DELTA_FETCH app PRIVATE
    src/delta_fetch.c
)

target_include_directories(app PRIVATE include)
