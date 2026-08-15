cmake_minimum_required(VERSION 3.20.0)

# The delta library lives in this repository but is consumed as a Zephyr
# module. This must come *before* find_package(Zephyr): the module list is read
# during Zephyr's own configure step, and appending afterwards is silently
# ignored.
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/lib/delta)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(playground_delta_update LANGUAGES C)

# Demo application only. The library reaches the app through its module include
# path (<delta/delta.h>), never through a relative path into lib/ - if a source
# file here ever needs "../lib/delta/...", the module wiring has broken.
target_sources(app PRIVATE
    src/main.c
    src/demo_shell.c
)

target_include_directories(app PRIVATE include)
