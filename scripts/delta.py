#!/usr/bin/env python3
"""Generate, inspect and verify DLTA delta files.

The on-disk format is documented once, in lib/delta_update/include/delta_update/delta_update.h. This file is the
other half of that contract; if you change one, change both, and re-run the
round-trip test in tests/delta_update.

The matcher here is a deliberately simple rsync-style one: index every position
of the source by a short block hash, then greedily take the longest match at
each position of the target. It is not bsdiff. It finds relocated and unchanged
runs, which is most of what a recompiled firmware image looks like, but it does
not model the byte-level *near* matches that make bsdiff so effective on
binaries with shifted addresses. Expect deltas a few times larger than bsdiff
would produce, in exchange for an applier that needs no suffix sort and no
decompressor on the device.

Usage:
    delta.py generate --source old.bin --target new.bin --output update.delta
    delta.py info update.delta
    delta.py apply --source old.bin --delta update.delta --output rebuilt.bin
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path

MAGIC = b"DLTA"
FORMAT_VERSION = 1
HEADER_SIZE = 32
HEADER_STRUCT = struct.Struct("<4sBBHIIIIII")

OP_END = 0
OP_COPY = 1
OP_INSERT = 2

# Block length used to seed a match. Shorter finds more matches but inflates the
# index and the false-positive rate; 16 is a reasonable middle for firmware.
BLOCK = 16

# A COPY costs 9 bytes (opcode + two u32s), so emitting one for a run shorter
# than that loses to just inserting the literal bytes.
MIN_MATCH = 24

# Cap on candidate positions kept per block hash. Highly repetitive regions
# (padding, zero fill) otherwise make matching quadratic.
MAX_CANDIDATES = 32


class DeltaError(Exception):
    """Raised when a delta is malformed or does not apply."""


@dataclass
class Header:
    version: int
    flags: int
    source_size: int
    source_crc: int
    target_size: int
    target_crc: int
    command_count: int

    def pack(self) -> bytes:
        body = HEADER_STRUCT.pack(
            MAGIC,
            self.version,
            self.flags,
            0,
            self.source_size,
            self.source_crc,
            self.target_size,
            self.target_crc,
            self.command_count,
            0,
        )[: HEADER_SIZE - 4]
        return body + struct.pack("<I", zlib.crc32(body))

    @classmethod
    def unpack(cls, raw: bytes) -> "Header":
        if len(raw) < HEADER_SIZE:
            raise DeltaError("delta is shorter than a header")

        magic, version, flags, reserved, src_size, src_crc, dst_size, dst_crc, count, hdr_crc = (
            HEADER_STRUCT.unpack(raw[:HEADER_SIZE])
        )

        if magic != MAGIC:
            raise DeltaError(f"bad magic {magic!r}, expected {MAGIC!r}")

        actual = zlib.crc32(raw[: HEADER_SIZE - 4])
        if hdr_crc != actual:
            raise DeltaError(f"header crc mismatch: stored {hdr_crc:08x}, actual {actual:08x}")

        if version != FORMAT_VERSION:
            raise DeltaError(f"unsupported format version {version}")

        if reserved != 0:
            raise DeltaError("reserved header field is not zero")

        return cls(version, flags, src_size, src_crc, dst_size, dst_crc, count)


def _match_length(src: bytes, a: int, dst: bytes, b: int) -> int:
    """Length of the common run at src[a:] and dst[b:], compared in blocks.

    Byte-at-a-time in Python is far too slow over megabyte images; comparing
    slices lets the C-level memcmp do the work, then narrows within the first
    differing block.
    """
    limit = min(len(src) - a, len(dst) - b)
    matched = 0
    step = 64

    while matched < limit:
        chunk = min(step, limit - matched)
        if src[a + matched : a + matched + chunk] == dst[b + matched : b + matched + chunk]:
            matched += chunk
            step = min(step * 2, 4096)
            continue

        for k in range(chunk):
            if src[a + matched + k] != dst[b + matched + k]:
                return matched + k
        return matched + chunk

    return matched


def _build_index(src: bytes) -> dict[bytes, list[int]]:
    index: dict[bytes, list[int]] = {}

    for i in range(len(src) - BLOCK + 1):
        key = src[i : i + BLOCK]
        bucket = index.get(key)
        if bucket is None:
            index[key] = [i]
        elif len(bucket) < MAX_CANDIDATES:
            bucket.append(i)

    return index


def diff(src: bytes, dst: bytes) -> list[tuple]:
    """Produce the command list turning `src` into `dst`."""
    index = _build_index(src)
    commands: list[tuple] = []
    literal = bytearray()
    i = 0
    n = len(dst)

    def flush_literal() -> None:
        if literal:
            commands.append((OP_INSERT, bytes(literal)))
            literal.clear()

    while i < n:
        best_offset = -1
        best_length = 0

        if i + BLOCK <= n:
            for candidate in index.get(dst[i : i + BLOCK], ()):
                length = _match_length(src, candidate, dst, i)
                if length > best_length:
                    best_offset, best_length = candidate, length

        if best_length >= MIN_MATCH:
            flush_literal()
            commands.append((OP_COPY, best_offset, best_length))
            i += best_length
        else:
            literal.append(dst[i])
            i += 1

    flush_literal()

    return commands


def encode(src: bytes, dst: bytes, commands: list[tuple]) -> bytes:
    body = bytearray()

    for command in commands:
        if command[0] == OP_COPY:
            body.append(OP_COPY)
            body += struct.pack("<II", command[1], command[2])
        elif command[0] == OP_INSERT:
            payload = command[1]
            body.append(OP_INSERT)
            body += struct.pack("<I", len(payload))
            body += payload
        else:
            raise DeltaError(f"cannot encode opcode {command[0]}")

    body.append(OP_END)

    header = Header(
        version=FORMAT_VERSION,
        flags=0,
        source_size=len(src),
        source_crc=zlib.crc32(src),
        target_size=len(dst),
        target_crc=zlib.crc32(dst),
        command_count=len(commands),
    )

    return header.pack() + bytes(body)


def apply(src: bytes, delta: bytes) -> bytes:
    """Reference applier, mirroring delta_update_apply() in C.

    Kept in step with the firmware implementation on purpose: it is what lets a
    round-trip be checked on the host before anything touches flash.
    """
    header = Header.unpack(delta)

    if len(src) != header.source_size:
        raise DeltaError(f"base image is {len(src)} bytes, delta expects {header.source_size}")

    actual_crc = zlib.crc32(src)
    if actual_crc != header.source_crc:
        raise DeltaError(
            f"base image mismatch: delta expects crc {header.source_crc:08x}, "
            f"this image is {actual_crc:08x}"
        )

    out = bytearray()
    pos = HEADER_SIZE

    def need(offset: int, count: int, n: int) -> None:
        """Bounds-check before reading operands.

        Every read from the delta stream goes through this. Without it a
        truncated file escapes as a struct.error rather than a DeltaError,
        which means the CLI tracebacks instead of exiting cleanly and the
        caller cannot distinguish "bad delta" from "bug in the tool". The C
        applier gets this for free because all of its reads go through one
        checked helper; this is the Python equivalent.
        """
        if offset + count > len(delta):
            raise DeltaError(f"delta truncated at command {n}")

    for n in range(header.command_count):
        need(pos, 1, n)

        op = delta[pos]
        pos += 1

        if op == OP_COPY:
            need(pos, 8, n)
            offset, length = struct.unpack_from("<II", delta, pos)
            pos += 8
            if offset + length > len(src):
                raise DeltaError(f"command {n} copies past the end of the base image")
            out += src[offset : offset + length]
        elif op == OP_INSERT:
            need(pos, 4, n)
            (length,) = struct.unpack_from("<I", delta, pos)
            pos += 4
            if pos + length > len(delta):
                raise DeltaError(f"command {n} inserts past the end of the delta")
            out += delta[pos : pos + length]
            pos += length
        elif op == OP_END:
            raise DeltaError(f"END after {n} of {header.command_count} commands")
        else:
            raise DeltaError(f"unknown opcode {op} at command {n}")

    if pos >= len(delta) or delta[pos] != OP_END:
        raise DeltaError("delta does not end with END")

    if len(out) != header.target_size:
        raise DeltaError(f"produced {len(out)} bytes, expected {header.target_size}")

    produced_crc = zlib.crc32(out)
    if produced_crc != header.target_crc:
        raise DeltaError(
            f"target crc mismatch: expected {header.target_crc:08x}, got {produced_crc:08x}"
        )

    return bytes(out)


def _summarise(header: Header, delta_size: int, commands: list[tuple] | None = None) -> str:
    ratio = 100.0 * delta_size / header.target_size if header.target_size else 0.0
    lines = [
        f"format version  {header.version}",
        f"base image      {header.source_size} bytes, crc {header.source_crc:08x}",
        f"target image    {header.target_size} bytes, crc {header.target_crc:08x}",
        f"commands        {header.command_count}",
        f"delta size      {delta_size} bytes ({ratio:.1f}% of the target image)",
    ]

    if commands is not None:
        copied = sum(c[2] for c in commands if c[0] == OP_COPY)
        inserted = sum(len(c[1]) for c in commands if c[0] == OP_INSERT)
        lines.append(f"reused          {copied} bytes from the base image")
        lines.append(f"new             {inserted} bytes carried in the delta")

    return "\n".join(lines)


def cmd_generate(args: argparse.Namespace) -> int:
    src = Path(args.source).read_bytes()
    dst = Path(args.target).read_bytes()

    commands = diff(src, dst)
    delta = encode(src, dst, commands)

    # Never ship a delta that has not been proven to reproduce the target
    # exactly. This is cheap here and impossible to recover from in the field.
    rebuilt = apply(src, delta)
    if rebuilt != dst:
        raise DeltaError("internal error: generated delta does not reproduce the target")

    Path(args.output).write_bytes(delta)

    header = Header.unpack(delta)
    print(_summarise(header, len(delta), commands))
    print(f"\nwrote {args.output}")

    return 0


def cmd_info(args: argparse.Namespace) -> int:
    delta = Path(args.delta).read_bytes()
    header = Header.unpack(delta)
    print(_summarise(header, len(delta)))
    return 0


def cmd_apply(args: argparse.Namespace) -> int:
    src = Path(args.source).read_bytes()
    delta = Path(args.delta).read_bytes()

    out = apply(src, delta)
    Path(args.output).write_bytes(out)

    print(f"reconstructed {len(out)} bytes -> {args.output}")

    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="delta.py",
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    sub = parser.add_subparsers(dest="command", required=True)

    gen = sub.add_parser("generate", help="build a delta from two images")
    gen.add_argument("--source", required=True, help="base image (what the device runs now)")
    gen.add_argument("--target", required=True, help="new image (what it should run)")
    gen.add_argument("--output", required=True, help="delta to write")
    gen.set_defaults(func=cmd_generate)

    info = sub.add_parser("info", help="describe a delta")
    info.add_argument("delta")
    info.set_defaults(func=cmd_info)

    app = sub.add_parser("apply", help="apply a delta on the host (reference implementation)")
    app.add_argument("--source", required=True)
    app.add_argument("--delta", required=True)
    app.add_argument("--output", required=True)
    app.set_defaults(func=cmd_apply)

    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    try:
        return args.func(args)
    except DeltaError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
