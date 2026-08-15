cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(zpatch_test LANGUAGES C)

set(APP_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

# Only the format core. The flash glue needs a real flash map and is covered on
# hardware instead; keeping it out is what lets these tests run anywhere.
target_sources(app PRIVATE
    src/main.c
    ${APP_ROOT}/src/delta/zpatch.c
)

target_include_directories(app PRIVATE
    src
    ${APP_ROOT}/src
)
