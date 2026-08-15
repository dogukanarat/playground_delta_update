# Delta update library.
#
# Consumed as a Zephyr module; nothing here knows about the demo application.

if(CONFIG_DELTA_UPDATE)
    zephyr_library_named(delta_update)

    # The format core is transport-agnostic on purpose: it talks to the world
    # through a struct of callbacks, which is what lets it be unit-tested over
    # plain RAM buffers with no flash driver in the picture.
    zephyr_library_sources(src/delta_update.c)

    zephyr_library_sources_ifdef(CONFIG_DELTA_UPDATE_FLASH src/delta_update_flash.c)
endif()

# Public headers. Deliberately outside the CONFIG_DELTA_UPDATE guard so that a
# consumer can include the header and compile out its own call sites without
# tripping over a missing include path.
zephyr_include_directories(include)
