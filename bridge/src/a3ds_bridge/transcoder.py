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


def _even(v: float) -> int:
    return max(2, int(round(v / 2.0)) * 2)


def build_vf(cfg: BridgeConfig, width: int, height: int, mode: int,
             src_w: int = 1280, src_h: int = 800) -> str:
    """Pacing + scaling filter chain.

    Pacing (fixes the 36 fps stutter-and-jump): the raw h264 demuxer's
    timestamps don't follow -use_wallclock_as_timestamps, so the old
    -r 30 -fps_mode cfr passed ~half of a 60-90 fps tablet stream (measured 36-43
    fps) in uneven bursts. Instead: stamp each frame with the real wall clock
    (RTCTIME), drop frames closer than min_frame_gap_ms to the previous kept one
    (no duplicates, ever), then renumber at 1/fps so x264 rate control sees a
    clean constant 30 fps.

    Scaling (Option D): the New 3DS XL top panel is 800 columns of half-width
    pixels, so every mode is encoded 800x240 with Lanczos + light CAS:
      Fit  - exact tablet aspect on half-width pixels (1280x800 -> 768x240), padded to 800
      Fill - aspect-preserving cover, centre-cropped to 800x240
      Wide - stretched to 800x240
    """
    gap = max(0.0, cfg.min_frame_gap_ms) / 1000.0
    pace = ("setpts='(RTCTIME-RTCSTART)/(TB*1000000)',"
            f"select='isnan(prev_selected_t)+gte(t-prev_selected_t\\,{gap:.4f})',"
            f"settb=1/{cfg.fps},setpts=N,")
    sw, sh = max(1, src_w), max(1, src_h)
    # 800-wide output = the panel's half-width pixels; 400-wide (legacy clients) = square pixels
    aspect_px = (2.0 if width >= 800 else 1.0) * sw / sh
    if mode == MODE_WIDE:
        scale = f"scale={width}:{height}:flags=lanczos"
    elif mode == MODE_FILL:
        cover_w = height * aspect_px
        if cover_w >= width:
            scale = (f"scale={_even(cover_w)}:{height}:flags=lanczos,"
                     f"crop={width}:{height}")
        else:
            scale = (f"scale={width}:{_even(width / aspect_px)}:flags=lanczos,"
                     f"crop={width}:{height}")
    else:
        fit_w = min(width, _even(height * aspect_px))
        fit_h = height
        if fit_w == width:
            fit_h = min(height, _even(width / aspect_px))
        scale = (f"scale={fit_w}:{fit_h}:flags=lanczos,"
                 f"pad={width}:{height}:(ow-iw)/2:(oh-ih)/2")
    vf = pace + scale + ",setsar=1"
    if cfg.sharpen > 0:
        vf += f",cas={cfg.sharpen:g}"
    return vf + ",format=yuv420p"


def build_ffmpeg_cmd(cfg: BridgeConfig, width: int, height: int, mode: int = MODE_FIT,
                     src_w: int = 1280, src_h: int = 800) -> list:
    """Annex-B H.264 on stdin -> Constrained Baseline 3.1 Annex-B on stdout.

    NOTE: do not use -fflags nobuffer - with a pipe it makes ffmpeg discard the
    whole first GOP (~4 s of startup delay).
    """
    vf = build_vf(cfg, width, height, mode, src_w, src_h)
    gop = cfg.fps * cfg.gop_seconds
    return [
        cfg.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
        "-fflags", "discardcorrupt", "-flags", "low_delay",
        "-probesize", "32768", "-analyzeduration", "0",
        "-use_wallclock_as_timestamps", "1",
        "-f", "h264", "-i", "pipe:0",
        "-an", "-vf", vf,
        "-c:v", "libx264", "-profile:v", "baseline", "-level", "3.1",
        "-preset", "ultrafast", "-tune", "zerolatency",
        "-bf", "0", "-refs", "1", "-g", str(gop), "-keyint_min", str(cfg.fps),
        "-sc_threshold", "0",
        "-x264-params", "sliced-threads=0:slices=1:rc-lookahead=0:sync-lookahead=0",
        "-b:v", cfg.bitrate, "-maxrate", cfg.bitrate, "-bufsize", cfg.bufsize,
        "-fps_mode", "passthrough",
        "-flush_packets", "1", "-avioflags", "direct",
        "-f", "h264", "pipe:1",
    ]


class Transcoder:
    def __init__(self, cfg: BridgeConfig) -> None:
        self.cfg = cfg
        self.width = cfg.video_width
        self.height = cfg.video_height
        self.mode = MODE_FIT
        self.src = (1280, 800)
        self.legacy = False  # set by the server when the 3DS hello lacks "audio=mono"
        self._proc: Optional[asyncio.subprocess.Process] = None
        self._err_task: Optional[asyncio.Task] = None
        self._header_cache: dict = {}  # nal type -> latest SPS/PPS (with start code)

    async def start(self, mode: int = MODE_FIT, src_w: int = 1280, src_h: int = 800) -> None:
        await self.stop()
        self.mode = mode
        self.src = (src_w, src_h)
        # v0.1.9: 800x240 in every mode; 3DS builds older than v0.1.9 only go
        # 800-wide in Wide mode, so they keep 400x240 for Fit/Fill.
        wide = mode == MODE_WIDE or not self.legacy
        self.width = self.cfg.wide_width if wide else self.cfg.video_width
        self.height = self.cfg.video_height
        cmd = build_ffmpeg_cmd(self.cfg, self.width, self.height, mode, src_w, src_h)
        log.info("starting ffmpeg (%dx%d mode=%d src=%dx%d vf=%s)", self.width, self.height, mode,
                 src_w, src_h, cmd[cmd.index("-vf") + 1])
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
