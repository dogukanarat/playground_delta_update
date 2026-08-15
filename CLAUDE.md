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

## Status: greenfield

As of this file's creation the directory is **empty and not a git repository**. Everything below
under "Intended layout" and "Workflow" describes conventions to establish, not structure to
discover. Update this file to describe reality as soon as reality exists — and delete this section
once it does.

## Environment reality check

The toolchain is **not currently on PATH**. Before assuming any build command will work, verify:

```sh
which west; echo "$ZEPHYR_BASE"; which arm-none-eabi-gcc; which imgtool
```

At last check: `west`, `arm-none-eabi-gcc`, and `imgtool` were absent and `ZEPHYR_BASE` was unset;
`cmake`, `ninja`, and `python3` (3.14) were present. If the Zephyr env is missing, say so rather
than running a build that will fail confusingly — the usual fix is activating the west workspace's
virtualenv and sourcing `zephyr/zephyr-env.sh`.

## Intended layout

- `scripts/` — Python tooling (patch generation, image packaging, update driver).
- `boards/` — per-board `.overlay` / `.conf` fragments, including flash partition layout.
- `docs/` or `requirements/` — the requirements being developed.
- `prj.conf`, `sysbuild.conf`, `CMakeLists.txt` — the Zephyr application itself.

## Workflow

Standard Zephyr/MCUboot commands apply; there is no custom wrapper yet:

```sh
west build -b <board> . --sysbuild        # sysbuild pulls in MCUboot as a sibling image
west build -t menuconfig                  # inspect resolved Kconfig
west flash
twister -T . -p <board>                   # test runs
```

Use `--sysbuild` from the start. Patch update is inherently a *two-image* problem (bootloader +
app, plus slot layout), and a non-sysbuild build hides exactly the part being studied.

## Things that matter for patch update specifically

- **Partition layout is the constraint.** Delta update needs somewhere to stage the patch in
  addition to the two image slots. Whenever a build breaks in a confusing way, check the devicetree
  partitions before checking the C.
- **A patch is only valid against one exact source image.** Any Python tooling that produces or
  applies a patch must pin and verify the base image version/hash; a mismatched base is the
  failure mode most worth designing against.
- **Keep the "old" image reproducible.** Delta update cannot be tested without a byte-identical
  prior build to diff from. Archive built images rather than rebuilding them.

## Related work

`../iot-endpoint` is a separate Zephyr application by the same author using sysbuild, twister, and
per-board overlays. It is a reasonable reference for house conventions, but it is **not** part of
this repository — do not edit it while working here.
