cmake_minimum_required(VERSION 3.20.0)

# The delta library lives in this repository but is consumed as a Zephyr
# module. This must come *before* find_package(Zephyr): the module list is read
# during Zephyr's own configure step, and appending afterwards is silently
# ignored.
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/lib/delta_update)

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
