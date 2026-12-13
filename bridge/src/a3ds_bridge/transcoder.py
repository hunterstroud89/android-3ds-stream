"""ffmpeg transcoder: inbound H.264 → 3DS-friendly H.264 + PCM."""

from __future__ import annotations

import asyncio
import logging
import struct
from typing import AsyncIterator, Optional, Tuple

from .config import BridgeConfig

log = logging.getLogger("a3ds.transcoder")


def build_ffmpeg_cmd(cfg: BridgeConfig, width: int, height: int) -> list[str]:
    """Read Annex-B H.264 on stdin; emit length-prefixed video + raw PCM on stdout muxed simply.

    We run two ffmpeg processes conceptually, but for v0.1 we use one process that
    outputs raw H.264 Annex-B on fd3-style via a pipe pair. Simpler approach:
    video-only ffmpeg writing Annex-B to stdout, and a parallel audio generator
    when source has no audio. For y700 video-only WS frames, audio is silence or
    optional AAC side-channel later.

    stdout framing from wrapper:
      [1 byte type][4 byte BE length][payload]
      type 1 = video NAL blob, type 2 = PCM chunk
    """
    return [
        cfg.ffmpeg,
        "-hide_banner",
        "-loglevel",
        "error",
        "-fflags",
        "nobuffer",
        "-flags",
        "low_delay",
        "-f",
        "h264",
        "-i",
        "pipe:0",
        "-an",
        "-c:v",
        "libx264",
        "-profile:v",
        "baseline",
        "-level",
        "3.1",
        "-bf",
        "0",
        "-g",
        str(cfg.fps),
        "-keyint_min",
        str(cfg.fps),
        "-sc_threshold",
        "0",
        "-preset",
        "ultrafast",
        "-tune",
        "zerolatency",
        "-pix_fmt",
        "yuv420p",
        "-vf",
        f"scale={width}:{height}:force_original_aspect_ratio=decrease,"
        f"pad={width}:{height}:(ow-iw)/2:(oh-ih)/2",
        "-b:v",
        cfg.bitrate,
        "-maxrate",
        cfg.bitrate,
        "-bufsize",
        cfg.bitrate,
        "-r",
        str(cfg.fps),
        "-f",
        "h264",
        "pipe:1",
    ]


class Transcoder:
    def __init__(self, cfg: BridgeConfig) -> None:
        self.cfg = cfg
        self.width = cfg.video_width
        self.height = cfg.video_height
        self._proc: Optional[asyncio.subprocess.Process] = None
        self._nal_buf = bytearray()

    async def start(self, wide: bool = False) -> None:
        await self.stop()
        self.width = self.cfg.wide_width if wide else self.cfg.video_width
        self.height = self.cfg.video_height
        cmd = build_ffmpeg_cmd(self.cfg, self.width, self.height)
        log.info("starting ffmpeg: %s", " ".join(cmd))
        self._proc = await asyncio.create_subprocess_exec(
            *cmd,
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )

    async def stop(self) -> None:
        if self._proc is None:
            return
        try:
            if self._proc.stdin:
                self._proc.stdin.close()
            self._proc.kill()
            await self._proc.wait()
        except ProcessLookupError:
            pass
        self._proc = None
        self._nal_buf.clear()

    async def write_h264(self, data: bytes) -> None:
        if not self._proc or not self._proc.stdin:
            return
        self._proc.stdin.write(data)
        await self._proc.stdin.drain()

    async def read_annex_b_chunks(self) -> AsyncIterator[bytes]:
        """Yield complete Annex-B NAL groups from ffmpeg stdout."""
        assert self._proc and self._proc.stdout
        buf = bytearray()
        while True:
            chunk = await self._proc.stdout.read(4096)
            if not chunk:
                break
            buf.extend(chunk)
            # Split on 00 00 01 / 00 00 00 01, emit previous NAL when next starts
            while True:
                # Find second start code
                idx = self._find_start(buf, 4 if buf[:4] == b"\x00\x00\x00\x01" else 3)
                if idx < 0:
                    break
                nal = bytes(buf[:idx])
                del buf[:idx]
                if len(nal) > 4:
                    yield nal
        if len(buf) > 4:
            yield bytes(buf)

    @staticmethod
    def _find_start(buf: bytearray, start_from: int) -> int:
        i = start_from
        n = len(buf)
        while i + 3 <= n:
            if buf[i : i + 3] == b"\x00\x00\x01":
                if i > 0 and buf[i - 1] == 0:
                    return i - 1
                return i
            i += 1
        return -1


def silence_pcm(frames: int = 512, rate: int = 32728) -> bytes:
    """Stereo s16le silence."""
    return b"\x00\x00" * 2 * frames
