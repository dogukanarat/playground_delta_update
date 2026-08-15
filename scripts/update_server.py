#!/usr/bin/env python3
"""CoAP update server - serves a delta to devices over Wi-Fi.

Stdlib only, like the rest of scripts/. CoAP is small enough that a correct
GET-with-block-wise-transfer server is a couple of hundred readable lines, and
that is worth more here than a dependency: you can watch every block leave the
host and correlate it with what the device logs.

Implements the subset the device actually needs:

  RFC 7252  base protocol - CON/NON requests, piggybacked ACK responses
  RFC 7959  Block2 - block-wise *response* transfer, which is what makes a
            multi-kilobyte delta fit through a constrained UDP path

Resources:

  GET /delta   the delta blob itself, application/octet-stream, block-wise
  GET /info    JSON metadata (size, CRC32, source/target sizes) so a device can
               log what it is about to fetch before committing flash to it

Usage:

    python3 scripts/update_server.py --file update.delta
    python3 scripts/update_server.py --file update.delta --host 0.0.0.0 --port 5683

Then on the device: `delta fetch`.

NOT FOR PRODUCTION. There is no DTLS, no authentication, and no access control:
anything on the network can read the delta and anything can pretend to be this
server. That is deliberate and acceptable here only because MCUboot's signature
check on the reconstructed image is what actually authorises a boot - see
docs/requirements.md REQ-SEC-1 and REQ-SEC-2.
"""

from __future__ import annotations

import argparse
import json
import logging
import socket
import struct
import sys
import zlib
from pathlib import Path

# --- CoAP wire constants (RFC 7252 §3, §12) -------------------------------

COAP_VERSION = 1

TYPE_CON = 0
TYPE_NON = 1
TYPE_ACK = 2
TYPE_RST = 3

CODE_EMPTY = 0x00
CODE_GET = 0x01


def code(cls: int, detail: int) -> int:
    """CoAP response code, e.g. code(2, 5) is 2.05 Content."""
    return (cls << 5) | detail


CODE_CONTENT = code(2, 5)
CODE_BAD_REQUEST = code(4, 0)
CODE_NOT_FOUND = code(4, 4)
CODE_METHOD_NOT_ALLOWED = code(4, 5)

OPT_CONTENT_FORMAT = 12
OPT_URI_PATH = 11
OPT_BLOCK2 = 23
OPT_SIZE2 = 28

FORMAT_OCTET_STREAM = 42
FORMAT_JSON = 50

PAYLOAD_MARKER = 0xFF

# SZX -> block size is 2**(SZX + 4), so SZX 0..6 spans 16..1024 bytes.
MAX_SZX = 6


def szx_to_size(szx: int) -> int:
    return 1 << (szx + 4)


def size_to_szx(size: int) -> int:
    szx = max(0, min(MAX_SZX, size.bit_length() - 5))
    return szx


class CoapError(Exception):
    """Malformed request; the server answers 4.00 rather than crashing."""


# --- Option codec (RFC 7252 §3.1) -----------------------------------------
#
# Options are delta-encoded and sorted by number. Each starts with a byte of
# (delta << 4) | length, where a nibble of 13 or 14 means "the real value is in
# the following 1 or 2 bytes, biased by 13 or 269". 15 is reserved.


def _encode_nibble(value: int) -> tuple[int, bytes]:
    if value < 13:
        return value, b""
    if value < 269:
        return 13, bytes([value - 13])
    return 14, struct.pack("!H", value - 269)


def encode_options(options: list[tuple[int, bytes]]) -> bytes:
    out = bytearray()
    previous = 0

    for number, value in sorted(options):
        delta_nibble, delta_ext = _encode_nibble(number - previous)
        len_nibble, len_ext = _encode_nibble(len(value))
        out.append((delta_nibble << 4) | len_nibble)
        out += delta_ext
        out += len_ext
        out += value
        previous = number

    return bytes(out)


def _decode_nibble(nibble: int, data: bytes, i: int) -> tuple[int, int]:
    if nibble == 13:
        if i >= len(data):
            raise CoapError("truncated option extension")
        return 13 + data[i], i + 1
    if nibble == 14:
        if i + 2 > len(data):
            raise CoapError("truncated option extension")
        return 269 + struct.unpack_from("!H", data, i)[0], i + 2
    if nibble == 15:
        raise CoapError("reserved option nibble 15")
    return nibble, i


def decode_options(data: bytes, i: int) -> tuple[list[tuple[int, bytes]], bytes]:
    options: list[tuple[int, bytes]] = []
    number = 0

    while i < len(data):
        if data[i] == PAYLOAD_MARKER:
            return options, data[i + 1 :]

        head = data[i]
        i += 1
        delta, i = _decode_nibble(head >> 4, data, i)
        length, i = _decode_nibble(head & 0x0F, data, i)

        if i + length > len(data):
            raise CoapError("option value runs past end of message")

        number += delta
        options.append((number, data[i : i + length]))
        i += length

    return options, b""


def encode_uint(value: int) -> bytes:
    """CoAP uint option: minimal length, zero encodes as empty."""
    if value == 0:
        return b""
    return value.to_bytes((value.bit_length() + 7) // 8, "big")


def decode_block(value: bytes) -> tuple[int, int, int]:
    """Block option value -> (num, more, szx). See RFC 7959 §2.2."""
    if len(value) > 3:
        raise CoapError("block option longer than 3 bytes")
    raw = int.from_bytes(value, "big")
    return raw >> 4, (raw >> 3) & 1, raw & 0x07


def encode_block(num: int, more: int, szx: int) -> bytes:
    return encode_uint((num << 4) | (more << 3) | szx)


# --- Messages -------------------------------------------------------------


class Message:
    def __init__(self, mtype, mcode, message_id, token, options=None, payload=b""):
        self.mtype = mtype
        self.mcode = mcode
        self.message_id = message_id
        self.token = token
        self.options = options or []
        self.payload = payload

    @classmethod
    def decode(cls, data: bytes) -> "Message":
        if len(data) < 4:
            raise CoapError("message shorter than a header")

        head = data[0]
        if (head >> 6) != COAP_VERSION:
            raise CoapError(f"unsupported CoAP version {head >> 6}")

        mtype = (head >> 4) & 0x03
        tkl = head & 0x0F
        if tkl > 8:
            raise CoapError(f"invalid token length {tkl}")

        mcode = data[1]
        message_id = struct.unpack_from("!H", data, 2)[0]

        if 4 + tkl > len(data):
            raise CoapError("truncated token")
        token = data[4 : 4 + tkl]

        options, payload = decode_options(data, 4 + tkl)

        return cls(mtype, mcode, message_id, token, options, payload)

    def encode(self) -> bytes:
        out = bytearray()
        out.append((COAP_VERSION << 6) | (self.mtype << 4) | len(self.token))
        out.append(self.mcode)
        out += struct.pack("!H", self.message_id)
        out += self.token
        out += encode_options(self.options)

        if self.payload:
            out.append(PAYLOAD_MARKER)
            out += self.payload

        return bytes(out)

    def path(self) -> str:
        return "/" + "/".join(v.decode("utf-8", "replace") for n, v in self.options if n == OPT_URI_PATH)

    def option(self, number: int) -> bytes | None:
        for n, v in self.options:
            if n == number:
                return v
        return None


# --- Server ---------------------------------------------------------------


class UpdateServer:
    def __init__(self, delta_path: Path, block_size: int):
        self.delta_path = delta_path
        self.max_szx = size_to_szx(block_size)
        self.log = logging.getLogger("update-server")
        self.blob = b""
        self.reload()

    def reload(self) -> None:
        """Re-read the delta from disk.

        Done on every request rather than once at startup so you can regenerate
        a delta and re-fetch without restarting the server - which is exactly
        the loop you are in while experimenting.
        """
        blob = self.delta_path.read_bytes()
        if blob != self.blob:
            self.blob = blob
            self.log.info(
                "serving %s (%d bytes, crc32 %08x)",
                self.delta_path.name,
                len(blob),
                zlib.crc32(blob),
            )

    def info(self) -> bytes:
        blob = self.blob
        meta = {"name": self.delta_path.name, "size": len(blob), "crc32": zlib.crc32(blob)}

        # Mirror the DLTA header if it looks like one, so /info is useful
        # without the device having to fetch the blob first.
        if len(blob) >= 32 and blob[:4] == b"DLTA":
            src_size, src_crc, dst_size, dst_crc = struct.unpack_from("<IIII", blob, 8)
            meta |= {
                "source_size": src_size,
                "source_crc32": src_crc,
                "target_size": dst_size,
                "target_crc32": dst_crc,
            }

        return json.dumps(meta, indent=2).encode()

    def respond(self, request: Message) -> Message | None:
        # A response to CON is a piggybacked ACK carrying the same message ID;
        # a response to NON is a fresh NON. Both echo the token, which is what
        # the client actually matches on.
        if request.mtype == TYPE_CON:
            reply_type, reply_id = TYPE_ACK, request.message_id
        else:
            reply_type, reply_id = TYPE_NON, request.message_id

        def reply(mcode, options=None, payload=b""):
            return Message(reply_type, mcode, reply_id, request.token, options or [], payload)

        if request.mcode != CODE_GET:
            return reply(CODE_METHOD_NOT_ALLOWED)

        path = request.path()

        if path == "/info":
            self.reload()
            return reply(
                CODE_CONTENT,
                [(OPT_CONTENT_FORMAT, encode_uint(FORMAT_JSON))],
                self.info(),
            )

        if path != "/delta":
            self.log.warning("404 for %s", path)
            return reply(CODE_NOT_FOUND)

        self.reload()
        return self._serve_blocks(request, reply)

    def _serve_blocks(self, request: Message, reply) -> Message:
        blob = self.blob

        # Honour a smaller block size if the client asks for one; never send a
        # larger block than it is prepared to receive.
        num, _more, szx = 0, 0, self.max_szx
        raw = request.option(OPT_BLOCK2)
        if raw is not None:
            num, _more, requested_szx = decode_block(raw)
            szx = min(requested_szx, self.max_szx)

        size = szx_to_size(szx)
        start = num * size

        if start >= len(blob) and len(blob) > 0:
            self.log.warning("block %d past end of %d-byte delta", num, len(blob))
            return reply(CODE_BAD_REQUEST)

        chunk = blob[start : start + size]
        more = 1 if start + size < len(blob) else 0

        options = [
            (OPT_CONTENT_FORMAT, encode_uint(FORMAT_OCTET_STREAM)),
            (OPT_BLOCK2, encode_block(num, more, szx)),
        ]

        # Size2 on the first block lets the device reject an oversized delta
        # before it erases anything.
        if num == 0:
            options.append((OPT_SIZE2, encode_uint(len(blob))))

        self.log.info(
            "block %-4d %5d..%-5d (%d bytes, szx=%d)%s",
            num,
            start,
            start + len(chunk),
            len(chunk),
            szx,
            "" if more else "  <- last",
        )

        return reply(CODE_CONTENT, options, chunk)

    def serve_forever(self, host: str, port: int) -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((host, port))

        self.log.info("listening on coap://%s:%d/delta", host, port)
        self.log.info("device side: `delta fetch`")

        while True:
            data, peer = sock.recvfrom(1500)

            try:
                request = Message.decode(data)
            except CoapError as exc:
                self.log.warning("dropping malformed datagram from %s: %s", peer, exc)
                continue

            try:
                response = self.respond(request)
            except CoapError as exc:
                self.log.warning("bad request from %s: %s", peer, exc)
                response = Message(
                    TYPE_ACK if request.mtype == TYPE_CON else TYPE_NON,
                    CODE_BAD_REQUEST,
                    request.message_id,
                    request.token,
                )

            if response is not None:
                sock.sendto(response.encode(), peer)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="update_server.py",
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--file", required=True, help="delta to serve (generated by delta.py)")
    parser.add_argument("--host", default="0.0.0.0", help="bind address (default: all interfaces)")
    parser.add_argument("--port", type=int, default=5683, help="CoAP port (default: 5683)")
    parser.add_argument(
        "--block-size",
        type=int,
        default=256,
        choices=[16, 32, 64, 128, 256, 512, 1024],
        help="maximum block size in bytes (default: 256)",
    )
    args = parser.parse_args(argv)

    logging.basicConfig(level=logging.INFO, format="%(asctime)s  %(message)s", datefmt="%H:%M:%S")

    path = Path(args.file)
    if not path.is_file():
        print(f"error: {path} does not exist", file=sys.stderr)
        return 1

    server = UpdateServer(path, args.block_size)

    try:
        server.serve_forever(args.host, args.port)
    except KeyboardInterrupt:
        print()
        return 0

    return 0


if __name__ == "__main__":
    sys.exit(main())
