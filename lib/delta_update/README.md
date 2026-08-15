# `delta` — delta update library

A Zephyr module implementing on-device reconstruction of a firmware image from
the running image plus a **delta**: a description of how the two differ.

This directory is self-contained. It has no dependency on the demo application
that ships alongside it, and it can be dropped into another tree by pointing
`ZEPHYR_EXTRA_MODULES` at it.

## Using it

```cmake
# Before find_package(Zephyr) — the module list is read during Zephyr's
# configure step, and appending afterwards is silently ignored.
list(APPEND ZEPHYR_EXTRA_MODULES /path/to/lib/delta_update)
```

```conf
CONFIG_DELTA_UPDATE=y
CONFIG_DELTA_UPDATE_FLASH=y   # needs FLASH, FLASH_MAP, STREAM_FLASH
```

```c
#include <delta_update/delta_update.h>        /* format core, no flash dependency */
#include <delta_update/delta_update_flash.h>  /* MCUboot-slot glue */
```

## What is and is not here

The library **reconstructs an image**. That is all.

It does not fetch deltas, decide when to update, request a swap, or confirm an
image. Those are policy, and they belong to the application — see `src/` in the
parent repository for one way of arranging them.

## Structure

| Path | Role |
| --- | --- |
| `include/delta_update/delta.h` | **The format specification**, plus the core API |
| `src/delta.c` | Format parsing and the apply loop, over an IO callback struct |
| `include/delta_update/delta_flash.h`, `src/delta_update_flash.c` | Binds the core to MCUboot slots and the staging partition |

The core deliberately talks to the world through a struct of callbacks rather
than calling flash APIs directly. That is what lets it be unit-tested over plain
RAM buffers with no flash driver in the picture, which is where all the
interesting rejection-path testing happens.

## Requirements on the integrator

- **A third flash partition, labelled `delta_partition` in devicetree.** Not
  optional and not a preference: `COPY` commands read the base image while the
  target is being written, so both image slots are busy for the whole apply pass
  and neither can hold the delta. This is the dominant cost of the technique.
- **MCUboot, or something equivalent, doing signature verification.** The CRC32s
  in a delta header catch corruption and mis-targeting. They are not
  authentication and must never be treated as such.

## Format

Specified once, at the top of `include/delta_update/delta.h`. Three implementations
must agree with it byte for byte:

- `src/delta.c` — the device applier
- `scripts/delta.py` — host generator and reference applier
- `tests/delta_update/src/test_vector.h` — generated, committed, feeds the generator's
  output through the C applier as a unit test

The last one exists so that a divergence between the first two fails the build
rather than failing in the field. Re-run `scripts/gen_test_vector.py` after any
format change.
