"""ffmpeg transcoder: tablet H.264 (Annex-B) -> 3DS-friendly H.264 Baseline."""

from __future__ import annotations

import asyncio
import logging
from typing import AsyncIterator, Optional

from .config import BridgeConfig

log = logging.getLogger("a3ds.transcoder")

MODE_FIT = 0
MODE_FILL = 1
MODE_WIDE = 2


def build_ffmpeg_cmd(cfg: BridgeConfig, width: int, height: int, mode: int = MODE_FIT) -> list:
    """Annex-B H.264 on stdin -> Constrained Baseline 3.1 Annex-B on stdout.

    The tablet sends frames only when the screen changes (and up to ~90/s when it
    animates), so frames are stamped with wall-clock time and re-timed to a
    constant cfg.fps (-fps_mode cfr).  NOTE: do not use -fflags nobuffer - with a
    pipe it makes ffmpeg discard the whole first GOP (~4 s of startup delay).
    """
    if mode == MODE_FILL:
        vf = (f"scale={width}:{height}:force_original_aspect_ratio=increase,"
              f"crop={width}:{height}")
    elif mode == MODE_WIDE:
        vf = f"scale={width}:{height}"  # 800x240 panel has half-width pixels: stretch
    else:
        vf = (f"scale={width}:{height}:force_original_aspect_ratio=decrease,"
              f"pad={width}:{height}:(ow-iw)/2:(oh-ih)/2")
    vf += ",format=yuv420p"
    return [
        cfg.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
        "-fflags", "discardcorrupt", "-flags", "low_delay",
        "-probesize", "32768", "-analyzeduration", "0",
        "-use_wallclock_as_timestamps", "1",
        "-f", "h264", "-i", "pipe:0",
        "-an", "-vf", vf,
        "-c:v", "libx264", "-profile:v", "baseline", "-level", "3.1",
        "-preset", "ultrafast", "-tune", "zerolatency",
        "-bf", "0", "-refs", "1", "-g", str(cfg.fps * cfg.gop_seconds), "-keyint_min", str(cfg.fps),
        "-sc_threshold", "0", "-x264-params", "sliced-threads=0:slices=1",
        "-b:v", cfg.bitrate, "-maxrate", cfg.bitrate, "-bufsize", cfg.bufsize,
        "-r", str(cfg.fps), "-fps_mode", "cfr",
        "-flush_packets", "1", "-avioflags", "direct",
        "-f", "h264", "pipe:1",
    ]


class Transcoder:
    def __init__(self, cfg: BridgeConfig) -> None:
        self.cfg = cfg
        self.width = cfg.video_width
        self.height = cfg.video_height
        self.mode = MODE_FIT
        self._proc: Optional[asyncio.subprocess.Process] = None
        self._err_task: Optional[asyncio.Task] = None
        self._header_cache: dict = {}  # nal type -> latest SPS/PPS (with start code)

    async def start(self, mode: int = MODE_FIT) -> None:
        await self.stop()
        self.mode = mode
        self.width = self.cfg.wide_width if mode == MODE_WIDE else self.cfg.video_width
        self.height = self.cfg.video_height
        cmd = build_ffmpeg_cmd(self.cfg, self.width, self.height, mode)
        log.info("starting ffmpeg (%dx%d mode=%d)", self.width, self.height, mode)
        self._proc = await asyncio.create_subprocess_exec(
            *cmd,
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        self._err_task = asyncio.create_task(self._drain_stderr(self._proc))
        # Prime the decoder with the latest parameter sets, if we have them.
        for t in (7, 8):
            if t in self._header_cache:
                await self.write_h264(self._header_cache[t])

    async def _drain_stderr(self, proc: asyncio.subprocess.Process) -> None:
        try:
            assert proc.stderr
            while True:
                line = await proc.stderr.readline()
                if not line:
                    break
                log.warning("ffmpeg: %s", line.decode("utf-8", "replace").rstrip()[:200])
        except asyncio.CancelledError:
            raise
        except Exception:
            pass

    async def stop(self) -> None:
        if self._err_task:
            self._err_task.cancel()
            self._err_task = None
        proc, self._proc = self._proc, None
        if proc is None:
            return
        try:
            if proc.stdin:
                proc.stdin.close()
            proc.kill()
            await proc.wait()
        except ProcessLookupError:
            pass

    async def write_h264(self, data: bytes) -> None:
        if len(data) > 4:
            off = 4 if data[:4] == b"\x00\x00\x00\x01" else (3 if data[:3] == b"\x00\x00\x01" else -1)
            if off > 0:
                t = data[off] & 0x1F
                if t in (7, 8):
                    self._header_cache[t] = data
        proc = self._proc
        if not proc or not proc.stdin or proc.stdin.is_closing():
            return
        try:
            proc.stdin.write(data)
            await proc.stdin.drain()
        except (BrokenPipeError, ConnectionResetError):
            pass

    async def read_annex_b_chunks(self) -> AsyncIterator[bytes]:
        """Yield one Annex-B NAL (with start code) at a time from ffmpeg stdout."""
        proc = self._proc
        assert proc and proc.stdout
        buf = bytearray()
        while True:
            chunk = await proc.stdout.read(8192)
            if not chunk:
                break
            buf.extend(chunk)
            while True:
                first = self._find_start(buf, 0)
                if first < 0:
                    del buf[:-3]
                    break
                if first > 0:
                    del buf[:first]
                sc = 4 if buf[:4] == b"\x00\x00\x00\x01" else 3
                nxt = self._find_start(buf, sc)
                if nxt < 0:
                    break
                nal = bytes(buf[:nxt])
                del buf[:nxt]
                if len(nal) > sc:
                    yield nal
        if len(buf) > 4:
            yield bytes(buf)

    @staticmethod
    def _find_start(buf: bytearray, start_from: int) -> int:
        """Index of the next start code (including a leading zero for 4-byte form)."""
        i = buf.find(b"\x00\x00\x01", start_from)
        if i < 0:
            return -1
        if i > 0 and buf[i - 1] == 0 and i - 1 >= start_from:
            return i - 1
        return i


def silence_pcm(frames: int = 512, rate: int = 32728) -> bytes:
    """Stereo s16le silence."""
    return b"\x00\x00" * 2 * frames
