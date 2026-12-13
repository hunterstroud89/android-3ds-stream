#!/usr/bin/env python3
"""Generate in-repo 3DS icon/banner assets (no external binary deps beyond stdlib)."""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
META = ROOT / "meta"
META.mkdir(parents=True, exist_ok=True)

# Homelab dark + emerald accent
BG = (0x0B, 0x0E, 0x14, 255)
FG = (0x10, 0xB9, 0x81, 255)  # emerald
MUTED = (0x2A, 0x32, 0x42, 255)
TEXT = (0xE5, 0xE7, 0xEB, 255)


def _chunk(tag: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def write_png(path: Path, width: int, height: int, rgba: bytes) -> None:
    assert len(rgba) == width * height * 4
    raw = b""
    stride = width * 4
    for y in range(height):
        raw += b"\x00" + rgba[y * stride : (y + 1) * stride]
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n"
    png += _chunk(b"IHDR", ihdr)
    png += _chunk(b"IDAT", zlib.compress(raw, 9))
    png += _chunk(b"IEND", b"")
    path.write_bytes(png)


def fill(w: int, h: int, color) -> bytearray:
    px = bytearray()
    for _ in range(w * h):
        px.extend(color)
    return px


def rect(buf: bytearray, w: int, x0: int, y0: int, x1: int, y1: int, color) -> None:
    for y in range(max(0, y0), min(h := (len(buf) // (w * 4)), y1)):
        for x in range(max(0, x0), min(w, x1)):
            i = (y * w + x) * 4
            buf[i : i + 4] = bytes(color)


def circle(buf: bytearray, w: int, cx: int, cy: int, r: int, color) -> None:
    h = len(buf) // (w * 4)
    r2 = r * r
    for y in range(max(0, cy - r), min(h, cy + r + 1)):
        for x in range(max(0, cx - r), min(w, cx + r + 1)):
            if (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r2:
                i = (y * w + x) * 4
                buf[i : i + 4] = bytes(color)


def gen_icon() -> None:
    w = h = 48
    buf = fill(w, h, BG)
    rect(buf, w, 2, 2, 46, 46, MUTED)
    rect(buf, w, 4, 4, 44, 44, BG)
    # "tablet" + 3DS hint
    rect(buf, w, 10, 12, 38, 30, MUTED)
    rect(buf, w, 12, 14, 36, 28, FG)
    circle(buf, w, 24, 36, 4, FG)
    write_png(META / "icon.png", w, h, bytes(buf))


def gen_banner() -> None:
    w, h = 256, 128
    buf = fill(w, h, BG)
    # subtle grid
    for x in range(0, w, 16):
        rect(buf, w, x, 0, x + 1, h, (0x12, 0x16, 0x20, 255))
    for y in range(0, h, 16):
        rect(buf, w, 0, y, w, y + 1, (0x12, 0x16, 0x20, 255))
    rect(buf, w, 16, 24, 240, 104, MUTED)
    rect(buf, w, 20, 28, 236, 100, BG)
    # emerald live bar
    rect(buf, w, 20, 28, 236, 36, FG)
    # fake screens
    rect(buf, w, 36, 48, 140, 90, (0x1A, 0x22, 0x30, 255))
    rect(buf, w, 148, 56, 220, 90, (0x1A, 0x22, 0x30, 255))
    circle(buf, w, 28, 32, 4, FG)
    write_png(META / "banner.png", w, h, bytes(buf))


def gen_banner_wav() -> None:
    """Silent 3-second mono 44100Hz 16-bit WAV (bannertool accepts wav)."""
    path = META / "banner.wav"
    rate = 44100
    seconds = 1
    nframes = rate * seconds
    data = b"\x00\x00" * nframes
    # Also write .cwav path as wav copy name expected by Makefile — bannertool can take wav.
    # Makefile uses banner.cwav; generate a minimal CWAV wrapper if needed.
    # Prefer WAV and point Makefile at it; also emit banner.cwav as identical WAV for tools
    # that sniff extension loosely. Real CWAV is Nintendo proprietary — use WAV named .cwav
    # only if bannertool requires; official bannertool accepts -a file.wav.
    wav = bytearray()
    wav += b"RIFF"
    wav += struct.pack("<I", 36 + len(data))
    wav += b"WAVEfmt "
    wav += struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16)
    wav += b"data"
    wav += struct.pack("<I", len(data))
    wav += data
    path.write_bytes(wav)


def main() -> None:
    gen_icon()
    gen_banner()
    gen_banner_wav()
    print(f"assets written to {META}")


if __name__ == "__main__":
    main()
