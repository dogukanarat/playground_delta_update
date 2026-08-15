# playground_patch_update

A learning project for **delta (patch) firmware update on Zephyr**: instead of shipping a
whole new image, ship a description of how the new image differs from the one already on
the device, and rebuild it there.

The goal is understanding, not a product. Everything here is sized to be read end to end:
the patch format is one page, the generator is one file, the applier is two.

## The idea in one paragraph

A delta update is an ordinary MCUboot update with a reconstruction step in front of it.
The device receives a patch, reads its **running image** out of the primary slot, and
writes a **rebuilt image** into the secondary slot by alternately copying runs from the
base and inserting literal bytes the patch carries. From that point on, nothing is
special: MCUboot verifies the signature on the rebuilt image, swaps, boots it on trial,
and reverts if it is never confirmed. The saving is bandwidth. The cost is a third flash
partition and a more interesting set of failure modes.

## Layout

| Path | What it is |
| --- | --- |
| `src/delta/zpatch.[ch]` | The format core — parse and apply, over an IO abstraction, no flash |
| `src/delta/zpatch_flash.c` | Binds the core to the MCUboot slots and the staging partition |
| `src/main.c` | Demo app and a `zpatch` shell command |
| `scripts/zpatch.py` | Host tool — generate, inspect, and apply patches |
| `boards/` | Flash layouts; the staging partition is the interesting part |
| `tests/zpatch/` | Unit tests for the format, mostly the rejection paths |
| `docs/requirements.md` | Requirements being developed from these experiments |

The format is specified once, at the top of `src/delta/zpatch.h`. `scripts/zpatch.py` is
the other half of that contract, and `scripts/gen_test_vector.py` keeps the two honest by
feeding a Python-generated patch into the C applier as a unit test.

## Getting started

The Python side needs nothing but a stdlib Python 3.10+, and works today:

```sh
# Any two files will do to see the shape of it.
python3 scripts/zpatch.py generate --source old.bin --target new.bin --output update.zpat
python3 scripts/zpatch.py info update.zpat
python3 scripts/zpatch.py apply --source old.bin --patch update.zpat --output rebuilt.bin
```

The firmware side needs a Zephyr workspace:

```sh
west init -l .
west update
west build -b native_sim --sysbuild .
twister -T tests -p native_sim
```

Prove things on `native_sim` before touching hardware. The layout in
`boards/esp32s3_devkitc.overlay` carries **unverified offsets** — read the warning at the
top of it before flashing anything.

## What to actually try

1. Build v1.0.0, keep the image. Bump `VERSION`, change something, build v1.0.1.
2. Generate a patch between them and look at `zpatch.py info` — what fraction of the
   image did a one-line source change actually disturb?
3. Write the patch into the staging partition, reboot, watch the reconstruction.
4. `zpatch upgrade`, watch MCUboot swap, then **do not confirm** — reboot again and watch
   it revert.

Step 4 is the one worth doing twice. The revert is the entire safety net, and it is easy
to build a system where it silently never fires.

## Things that will bite

- **Archive your release images.** A patch is only valid against one exact base image,
  byte for byte. Losing v1.0.0's binary means you can never again build a patch for
  devices running it. `west.yml` pins Zephyr for the same reason — an unpinned toolchain
  quietly changes the bytes of every build.
- **The staging partition is the real cost.** Not the algorithm. See REQ-R-1.
- **CRC32 is not a signature.** The patch header's checksums catch corruption and
  mis-targeting. MCUboot's signature check is what authorises the image. See REQ-SEC-1.

## Status

The format core, the host tool, and the unit tests are written and the round trip is
verified on the host. The flash-backed path and the board layouts are **written but not
yet built or run** — there is no Zephyr workspace in this tree yet. Expect to fix things
on first build; `docs/requirements.md` §6 lists what is most likely to be wrong.
