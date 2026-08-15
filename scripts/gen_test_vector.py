#!/usr/bin/env python3
"""Regenerate the C test vector from the Python patch generator.

The point of this file is cross-implementation agreement. The unit test in
tests/zpatch links the C applier against a patch that was produced by the
Python generator, so a divergence between the two implementations - a struct
packing slip, an endianness mistake, a CRC seeded differently - fails the build
instead of failing in the field.

Run after any change to the format:

    python3 scripts/gen_test_vector.py
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import zpatch  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "tests" / "zpatch" / "src" / "test_vector.h"


def make_images() -> tuple[bytes, bytes]:
    """A base and target chosen to exercise all three command types.

    Deterministic on purpose - a random vector that fails is a vector nobody can
    reproduce. The target keeps a long prefix, replaces a middle run, inserts a
    block that shifts the tail, and keeps a long suffix.
    """
    base = bytes((i * 7 + 11) & 0xFF for i in range(512))
    target = base[:200] + b"NEW-CONTENT-HERE" * 4 + base[240:]

    return base, target


def as_c_array(data: bytes, name: str) -> str:
    lines = [f"static const uint8_t {name}[] = {{"]

    for i in range(0, len(data), 12):
        chunk = ", ".join(f"0x{b:02x}" for b in data[i : i + 12])
        lines.append(f"    {chunk},")

    lines.append("};")

    return "\n".join(lines)


def main() -> int:
    base, target = make_images()
    patch = zpatch.encode(base, target, zpatch.diff(base, target))

    # Prove the vector before writing it; a broken vector would turn every
    # future test failure into a false alarm.
    assert zpatch.apply(base, patch) == target

    header = zpatch.Header.unpack(patch)

    body = f"""/*
 * GENERATED FILE - do not edit by hand.
 * Regenerate with: python3 scripts/gen_test_vector.py
 *
 * Base and target images plus the patch between them, produced by the Python
 * generator in scripts/zpatch.py. The C applier must reproduce `tv_target`
 * exactly from `tv_base` and `tv_patch`.
 *
 * base:   {header.source_size} bytes, crc {header.source_crc:08x}
 * target: {header.target_size} bytes, crc {header.target_crc:08x}
 * patch:  {len(patch)} bytes, {header.command_count} commands
 */

#ifndef TEST_VECTOR_H_
#define TEST_VECTOR_H_

#include <stdint.h>

{as_c_array(base, "tv_base")}

{as_c_array(target, "tv_target")}

{as_c_array(patch, "tv_patch")}

#endif /* TEST_VECTOR_H_ */
"""

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(body)

    print(f"wrote {OUT.relative_to(REPO)}")
    print(f"  base {header.source_size}B -> target {header.target_size}B via {len(patch)}B patch")

    return 0


if __name__ == "__main__":
    sys.exit(main())
