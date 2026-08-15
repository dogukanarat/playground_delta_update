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

## Status: scaffolded, not yet built

The tree is written but **has never been compiled** — there is no Zephyr workspace here yet
(`west init -l . && west update` creates one). Treat the C and the board overlays as unverified:
they are careful, not proven. The Python tooling *is* verified — its round trip and rejection paths
were exercised on the host.

Practical consequence: `zephyr/*` includes will not resolve, so clangd/IDE diagnostics on any `.c`
file here are dominated by missing-header noise. Don't chase those. Real problems in this tree look
like Kconfig/devicetree/module-wiring mismatches, not undeclared `LOG_INF`.

## Environment reality check

The toolchain is **not currently on PATH**. Before assuming any build command will work, verify:

```sh
which west; echo "$ZEPHYR_BASE"; which arm-none-eabi-gcc; which imgtool
```

At last check: `west`, `arm-none-eabi-gcc`, and `imgtool` were absent and `ZEPHYR_BASE` was unset;
`cmake`, `ninja`, and `python3` (3.14) were present. If the Zephyr env is missing, say so rather
than running a build that will fail confusingly — the usual fix is activating the west workspace's
virtualenv and sourcing `zephyr/zephyr-env.sh`.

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

Standard Zephyr/MCUboot commands; there is no custom wrapper:

```sh
west init -l . && west update             # first time only
west build -b native_sim --sysbuild .
west build -t menuconfig                  # inspect resolved Kconfig
twister -T tests -p native_sim            # format unit tests, no hardware needed
```

Host tooling needs no Zephyr and runs today:

```sh
python3 scripts/delta.py generate --source old.bin --target new.bin --output p.delta
python3 scripts/delta.py info p.delta
python3 scripts/update_server.py --file p.delta      # CoAP server for `delta fetch`
```

`update_server.py` is a hand-rolled CoAP server (stdlib only, RFC 7252 + Block2 from RFC 7959).
It has been validated against `aiocoap` — an independent implementation — not just against
itself. If you change the option codec, re-run that check rather than trusting a round trip
through your own client.

Prove changes on `native_sim` before hardware. `boards/esp32s3_devkitc.overlay` carries
**unverified flash offsets** and a warning to match — a wrong layout there bricks a device into
serial recovery.

Use `--sysbuild` from the start. Delta update is inherently a *two-image* problem (bootloader +
app, plus slot layout), and a non-sysbuild build hides exactly the part being studied.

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
