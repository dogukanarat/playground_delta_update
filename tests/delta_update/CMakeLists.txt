cmake_minimum_required(VERSION 3.20.0)

# Same module wiring as the application, so the tests exercise the library
# exactly as a consumer sees it - through <delta_update/delta_update.h>, not through a
# relative include into lib/.
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/../../lib/delta_update)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(delta_update_test LANGUAGES C)

target_sources(app PRIVATE src/main.c)

target_include_directories(app PRIVATE src)
