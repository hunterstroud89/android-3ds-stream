"""Little-endian A3DS framed packet helpers."""

from __future__ import annotations

import struct
from enum import IntEnum
from typing import Optional, Tuple

MAGIC = 0x53443341  # 'A3DS'
HEADER_SIZE = 12
MAX_PAYLOAD = 1024 * 1024
HEADER_STRUCT = struct.Struct("<IHH I".replace(" ", ""))  # I H H I


class PacketType(IntEnum):
    VIDEO = 1
    AUDIO = 2
    INPUT = 3
    TOUCH = 4
    CONTROL = 5
    TELEMETRY = 6
    HELLO = 7
    LOG = 8


def pack_header(ptype: int, flags: int = 0, length: int = 0) -> bytes:
    if length < 0 or length > MAX_PAYLOAD:
        raise ValueError(f"payload length out of range: {length}")
    return HEADER_STRUCT.pack(MAGIC, int(ptype) & 0xFFFF, int(flags) & 0xFFFF, length)


def unpack_header(data: bytes) -> Tuple[int, int, int]:
    if len(data) < HEADER_SIZE:
        raise ValueError("header too short")
    magic, ptype, flags, length = HEADER_STRUCT.unpack_from(data)
    if magic != MAGIC:
        raise ValueError(f"bad magic: 0x{magic:08x}")
    if length > MAX_PAYLOAD:
        raise ValueError(f"payload too large: {length}")
    return ptype, flags, length


def pack_frame(ptype: int, payload: bytes = b"", flags: int = 0) -> bytes:
    payload = payload or b""
    return pack_header(ptype, flags, len(payload)) + payload


def unpack_frame(data: bytes) -> Tuple[int, int, bytes]:
    ptype, flags, length = unpack_header(data)
    need = HEADER_SIZE + length
    if len(data) < need:
        raise ValueError(f"frame truncated: have {len(data)} need {need}")
    return ptype, flags, data[HEADER_SIZE:need]


class FrameReader:
    """Incremental TCP frame reassembler."""

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, chunk: bytes) -> None:
        self._buf.extend(chunk)

    def next_frame(self) -> Optional[Tuple[int, int, bytes]]:
        if len(self._buf) < HEADER_SIZE:
            return None
        try:
            _ptype, _flags, length = unpack_header(self._buf)
        except ValueError:
            # Resync: drop one byte on bad magic
            del self._buf[0]
            return None
        need = HEADER_SIZE + length
        if len(self._buf) < need:
            return None
        frame = bytes(self._buf[:need])
        del self._buf[:need]
        return unpack_frame(frame)
