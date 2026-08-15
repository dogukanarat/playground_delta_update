# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project purpose

A learning/demo playground for **patch (delta) firmware update in Zephyr**. The goal is not a
production product — it is to work out *how patch update actually behaves*, and to produce three
kinds of artifact along the way:

1. **Requirements** — written up as the mechanism is understood.
2. **Python tooling** — scripts that build, diff, package, and drive updates.
3. **Zephyr configuration** — `prj.conf` / Kconfig / sysbuild / partition layouts that make the
   update path work on target.

Treat requirements and configuration as first-class deliverables here, not as scaffolding around
the code. When a behavior is discovered experimentally, the finding belongs in the requirements
document, not only in a commit message.

## Status: scaffolded, not yet built

The tree is written but **has never been compiled** — there is no Zephyr workspace here yet
(`west init -l . && west update` creates one). Treat the C and the board overlays as unverified:
they are careful, not proven. The Python tooling *is* verified — its round trip and rejection paths
were exercised on the host.

Practical consequence: `zephyr/*` includes will not resolve, so clangd/IDE diagnostics on
`src/**.c` are dominated by missing-header noise. Don't chase those. Real problems in this tree
look like Kconfig/devicetree mismatches, not undeclared `LOG_INF`.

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

**`src/delta/zpatch.h` is the single source of truth for the ZPAT wire format.** Three things
implement it and must agree byte for byte:

- `src/delta/zpatch.c` — the device applier
- `scripts/zpatch.py` — the host generator *and* a reference applier
- `tests/zpatch/src/test_vector.h` — generated, committed, feeds Python output into the C applier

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
python3 scripts/zpatch.py generate --source old.bin --target new.bin --output p.zpat
python3 scripts/zpatch.py info p.zpat
```

Prove changes on `native_sim` before hardware. `boards/esp32s3_devkitc.overlay` carries
**unverified flash offsets** and a warning to match — a wrong layout there bricks a device into
serial recovery.

Use `--sysbuild` from the start. Patch update is inherently a *two-image* problem (bootloader +
app, plus slot layout), and a non-sysbuild build hides exactly the part being studied.

## Things that matter for patch update specifically

- **Partition layout is the constraint.** Delta update needs somewhere to stage the patch in
  addition to the two image slots. Whenever a build breaks in a confusing way, check the devicetree
  partitions before checking the C.
- **A patch is only valid against one exact source image.** Base identity is checked *before* the
  secondary slot is erased, so a mis-targeted patch costs a read pass and leaves the device
  bootable. Preserve that ordering in any change to `zpatch_flash_apply()`.
- **Keep the "old" image reproducible.** Delta update cannot be tested without a byte-identical
  prior build to diff from. Archive built images rather than rebuilding them; this is also why
  `west.yml` pins Zephyr.
- **CRC32 is integrity, never authenticity.** MCUboot's signature check on the reconstructed image
  is the security boundary. Don't add crypto to the patch format to "harden" it — see
  `docs/requirements.md` REQ-SEC-1 for why the applier is allowed to be this simple.
- **Style is house style, not upstream Zephyr.** 4-space indent, Allman braces, 100 columns, per
  `.clang-format` (copied from `../iot-endpoint`). Kconfig files still use tabs.

## Related work

`../iot-endpoint` is a separate Zephyr application by the same author using sysbuild, twister, and
per-board overlays. It is a reasonable reference for house conventions, but it is **not** part of
this repository — do not edit it while working here.
