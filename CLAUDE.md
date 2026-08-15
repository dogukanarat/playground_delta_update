# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project purpose

A learning/demo playground for **delta update** in Zephyr. The goal is not a production product —
it is to work out *how delta update actually behaves*, and to produce three kinds of artifact
along the way:

1. **Requirements** — written up as the mechanism is understood.
2. **Python tooling** — scripts that build, diff, package, and drive updates.
3. **Zephyr configuration** — `prj.conf` / Kconfig / sysbuild / partition layouts that make the
   update path work on target.

Treat requirements and configuration as first-class deliverables here, not as scaffolding around
the code. When a behavior is discovered experimentally, the finding belongs in the requirements
document, not only in a commit message.

**Terminology: it is "delta update", never "patch".** The repository directory is still named
`playground_patch_update` for historical reasons; nothing inside it should follow that lead. The
format is `DLTA`, files are `.delta`, and the artifact is *a delta*.

## Library / application split

`lib/delta_update` is a self-contained Zephyr module, wired in by `ZEPHYR_EXTRA_MODULES` in the root
`CMakeLists.txt` (which must stay *above* `find_package(Zephyr)` — the module list is read during
Zephyr's configure step and a later append is silently ignored). `tests/delta_update` wires it the same
way, on purpose, so the tests exercise the library exactly as a consumer sees it.

Keep the boundary:

- The library **reconstructs an image**, and has no opinion about when to do so or where a delta
  came from. Transports feed it through `delta_update_flash_stage_begin/write/finish()`, so no
  transport needs to know the partition is called `delta_partition`.
- The demo in `src/` + `include/` owns policy — when to apply, when to request a swap, when to
  confirm — and owns the CoAP transport in `src/delta_fetch.c`. Its Kconfig options are
  `APP_DELTA_*`; the library's are `DELTA_UPDATE_*`.
- `src/` reaches the library only through `<delta_update/delta_update.h>`. A relative include into `lib/` from
  application code means the module wiring has broken; fix the wiring, don't paper over it.

## Status: builds and tests pass

Both targets build and the unit tests run green. What is verified, and what is not:

- **Verified**: unit tests (8/8) executed on `qemu_riscv32`, including the C applier reproducing
  the Python-generated vector byte-for-byte; the `esp32s3_devkitc` image builds with sysbuild +
  MCUboot, with the CoAP transport compiled in; the host tooling round trip and its rejection
  paths; `update_server.py` against `aiocoap`.
- **Not verified**: anything requiring the device to actually run. No flash, no Wi-Fi association,
  no CoAP fetch on target, no MCUboot swap, no revert. Compiling is not working.

## Environment (this machine)

There is an existing Zephyr workspace at `~/zephyrproject` — **do not create another one**, and do
not `west init -l .` in this repo. Zephyr is on `main` at `0a9cc79d760` (v4.4.0-8029), which is
what `west.yml` pins. SDK 1.0.1 lives at `~/zephyr-sdk-1.0.1` with the `xtensa-espressif_esp32s3`
and `riscv64` toolchains installed (no ARM).

```sh
export ZEPHYR_BASE=~/zephyrproject/zephyr
export PATH="$HOME/zephyrproject/.venv/bin:$PATH"   # west, esptool

cd ~/zephyrproject   # west needs to run from inside the workspace
west build -b esp32s3_devkitc/esp32s3/procpu --sysbuild -d <builddir> ~/workspace/playground_patch_update
```

**`native_sim` does not work on macOS** — Zephyr's POSIX arch is Linux-only. Use `qemu_riscv32`
for host-side testing here; that is what the tests are pinned to. `boards/native_sim.*` is kept
for Linux users.

```sh
twister -T tests -p qemu_riscv32
```

## Build traps specific to this tree

All three of these were hit for real, and all three fail in ways that do not mention the cause:

1. **Sysbuild suppresses `boards/<board>.overlay` and `boards/<board>.conf` auto-discovery.** The
   root `CMakeLists.txt` injects both explicitly via `EXTRA_DTC_OVERLAY_FILE` / `EXTRA_CONF_FILE`.
   The overlay failure is loud but misleading (an undeclared `DT_..._PARTITION_ID` deep inside
   `flash_map.h`); **the conf failure is silent** — the build succeeds and just omits Wi-Fi, CoAP
   and `delta_fetch.c`. Always confirm `CONFIG_APP_DELTA_FETCH=y` in the generated `.config`
   rather than trusting a green build.
2. **`BOARD` is empty in the app `CMakeLists.txt` under sysbuild.** It arrives later, when the
   boilerplate loads `SYSBUILD_CACHE`. The injection code reads the board out of that cache file.
   A naive `${BOARD}` yields `boards/.overlay`, which does not exist, and the block is skipped
   without a word.
3. **Espressif partitions need `compatible = "zephyr,mapped-partition"`.** A partition node with
   no compatible gets no `PARTITION_ID` generated, while every sibling resolves fine.

## The one invariant

**`lib/delta_update/include/delta_update/delta_update.h` is the single source of truth for the DLTA wire format.** Three things
implement it and must agree byte for byte:

- `lib/delta_update/src/delta_update.c` — the device applier
- `scripts/delta.py` — the host generator *and* a reference applier
- `tests/delta_update/src/test_vector.h` — generated, committed, feeds Python output into the C applier

Change the format and you change all three. Always re-run `python3 scripts/gen_test_vector.py`
afterwards; the test vector is what makes a divergence fail the build instead of failing in the
field. CRC32s are seeded at 0 so Zephyr's `crc32_ieee_update()` and Python's `zlib.crc32()`
produce identical values — don't "fix" that seed.

## Workflow

Build commands are in "Environment (this machine)" above — note they run from `~/zephyrproject`,
not from this repo, because west resolves its workspace from the current directory.

Host tooling needs no Zephyr at all:

```sh
python3 scripts/delta.py generate --source old.bin --target new.bin --output p.delta
python3 scripts/delta.py info p.delta
python3 scripts/update_server.py --file p.delta      # CoAP server for `delta fetch`
```

`update_server.py` is a hand-rolled CoAP server (stdlib only, RFC 7252 + Block2 from RFC 7959).
It has been validated against `aiocoap` — an independent implementation — not just against
itself. If you change the option codec, re-run that check rather than trusting a round trip
through your own client.

Prove changes with `twister -T tests -p qemu_riscv32` before hardware — it is seconds, needs no
board, and is where the format bugs surface.

Use `--sysbuild` for hardware. Delta update is inherently a *two-image* problem (bootloader + app,
plus slot layout), and a non-sysbuild build hides exactly the part being studied. The tests build
without sysbuild on purpose, which is also why the overlay/conf injection is guarded on `SYSBUILD`.

The esp32s3 flash layout is now checked against the board's real partition table: the board uses
the **4 MB** Espressif AMP table regardless of the 16 MB fitted, and the staging partition is
carved out of `scratch` — free only because MCUboot is configured for swap-using-move. Changing
that Kconfig choice collides with this overlay.

## Things that matter for delta update specifically

- **Partition layout is the constraint.** Delta update needs somewhere to stage the delta in
  addition to the two image slots. Whenever a build breaks in a confusing way, check the devicetree
  partitions before checking the C.
- **A delta is only valid against one exact source image.** Base identity is checked *before* the
  secondary slot is erased, so a mis-targeted delta costs a read pass and leaves the device
  bootable. Preserve that ordering in any change to `delta_update_flash_apply()`.
- **Keep the "old" image reproducible.** Delta update cannot be tested without a byte-identical
  prior build to diff from. Archive built images rather than rebuilding them; this is also why
  `west.yml` pins Zephyr.
- **CRC32 is integrity, never authenticity.** MCUboot's signature check on the reconstructed image
  is the security boundary. Don't add crypto to the delta format to "harden" it — see
  `docs/requirements.md` REQ-SEC-1 for why the applier is allowed to be this simple.
- **Style is house style, not upstream Zephyr.** 4-space indent, Allman braces, 100 columns, per
  `.clang-format` (copied from `../iot-endpoint`). Kconfig files still use tabs.

## Related work

`../iot-endpoint` is a separate Zephyr application by the same author using sysbuild, twister, and
per-board overlays. It is a reasonable reference for house conventions, but it is **not** part of
this repository — do not edit it while working here.
