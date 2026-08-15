# playground_patch_update

A learning project for **delta update** on Zephyr: instead of shipping a whole new firmware
image, ship a description of how the new image differs from the one already on the device,
and rebuild it there.

The goal is understanding, not a product. Everything here is sized to be read end to end:
the format is one page, the generator one file, the applier two.

> The directory is named `playground_patch_update` for historical reasons. The literature
> term is **delta update**, and that is what the code, the config, and the docs use.

## The idea in one paragraph

A delta update is an ordinary MCUboot update with a reconstruction step in front of it.
The device receives a **delta**, reads its **running image** out of the primary slot, and
writes a **rebuilt image** into the secondary slot by alternately copying runs from the
base and inserting literal bytes the delta carries. From that point on nothing is special:
MCUboot verifies the signature on the rebuilt image, swaps, boots it on trial, and reverts
if it is never confirmed. The saving is bandwidth. The cost is a third flash partition and
a more interesting set of failure modes.

## Layout

The library and the demo are deliberately separate. `lib/delta_update` is a self-contained Zephyr
module that knows nothing about the application; the demo consumes it through
`ZEPHYR_EXTRA_MODULES` and reaches it only via `<delta_update/delta_update.h>`.

| Path | What it is |
| --- | --- |
| `lib/delta_update/` | **The library** — a standalone Zephyr module. See its own README |
| `src/`, `include/` | **The demo app** — boot reporting, the `delta` shell command, update policy |
| `scripts/delta.py` | Host tool — generate, inspect, and apply deltas |
| `scripts/update_server.py` | CoAP update server — serves a delta to the device over Wi-Fi |
| `boards/` | Flash layouts; the staging partition is the interesting part |
| `tests/delta_update/` | Unit tests for the format, mostly the rejection paths |
| `docs/requirements.md` | Requirements being developed from these experiments |

The split is worth preserving. The library reconstructs an image and has no opinion about
when to do so; deciding when to apply, when to swap, and when to confirm is application
policy and lives in `src/`. If anything in `src/` ever needs a relative include into
`lib/`, the module wiring has broken.

## Getting started

The host side needs nothing but a stdlib Python 3.10+, and works today:

```sh
# Any two files will do to see the shape of it.
python3 scripts/delta.py generate --source old.bin --target new.bin --output update.delta
python3 scripts/delta.py info update.delta
python3 scripts/delta.py apply --source old.bin --delta update.delta --output rebuilt.bin
```

The firmware side needs a Zephyr workspace. Note `native_sim` is **Linux-only** — Zephyr's
POSIX arch will not build on macOS, so the tests target QEMU instead:

```sh
export ZEPHYR_BASE=~/zephyrproject/zephyr

# Unit tests: seconds, no hardware. Pick a platform your SDK has a toolchain for.
twister -T tests -p qemu_riscv32

# Hardware, with MCUboot:
cd ~/zephyrproject
west build -b esp32s3_devkitc/esp32s3/procpu --sysbuild -d build ~/workspace/playground_patch_update
west flash -d build
```

Run the unit tests before touching hardware — that is where format bugs surface.

## The full loop, over Wi-Fi

**On the host** — generate a delta between two builds and serve it:

```sh
python3 scripts/delta.py generate --source v1.bin --target v2.bin --output update.delta
python3 scripts/update_server.py --file update.delta          # coap://<host-ip>:5683/delta
```

The server logs every block as it leaves, so you can correlate it with the device's side of
the transfer. It re-reads the file on each request — regenerate a delta and re-fetch without
restarting it.

**On the device** — join the network with Zephyr's stock `wifi` command, then drive the update:

```
wifi connect -s "<ssid>" -k 1 -p "<password>"
net iface                        # confirm you got an address

delta fetch 192.168.1.100        # CoAP block-wise -> staging partition
delta status                     # version, staged, confirmed
delta apply                      # reconstruct into the secondary slot
delta upgrade                    # request a revertible swap, reboot
delta confirm                    # only once you believe the new image is good
```

`fetch` and `apply` are separate on purpose. A delta that arrives intact can still be for the
wrong base image, and that is only discoverable at apply time, when the running image is
there to check against.

## What to actually try

1. Build v1.0.0, keep the image. Bump `VERSION`, change something, build v1.0.1.
2. Generate a delta between them and run `delta.py info` — what fraction of the image did
   a one-line source change actually disturb? (On a 33 KB test binary, a version string plus
   one constant produced a 167-byte delta: 0.5%.)
3. `delta fetch`, then `delta apply`, and watch the reconstruction.
4. `delta upgrade`, watch MCUboot swap, then **do not confirm** — reboot again and watch it
   revert.

Step 4 is the one worth doing twice. The revert is the entire safety net, and it is easy to
build a system where it silently never fires.

## Things that will bite

- **Archive your release images.** A delta is only valid against one exact base image, byte
  for byte. Losing v1.0.0's binary means you can never again build a delta for devices
  running it. `west.yml` pins Zephyr for the same reason — an unpinned toolchain quietly
  changes the bytes of every build.
- **The staging partition is the real cost.** Not the algorithm. See REQ-R-1.
- **CRC32 is not a signature.** The delta header's checksums catch corruption and
  mis-targeting. MCUboot's signature check is what authorises the image. See REQ-SEC-1.

## Status

Builds clean and the unit tests pass. Specifically verified:

- 8/8 unit tests executed on `qemu_riscv32`, including the C applier reproducing the
  Python-generated vector byte-for-byte
- `esp32s3_devkitc` builds with sysbuild + MCUboot, CoAP transport compiled in
- host round trip and rejection paths, and `update_server.py` checked against `aiocoap`

**Nothing has run on hardware.** No flash, no Wi-Fi association, no CoAP fetch on target, no
MCUboot swap, no revert. Compiling is not working, and the interesting failure modes all live
past that line. `docs/requirements.md` §6 lists what is most likely to bite first.
