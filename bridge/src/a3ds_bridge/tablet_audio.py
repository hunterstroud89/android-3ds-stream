"""Live Lenovo Y700 game audio for the 3DS.

Mechanism (verified against the running y700 ws-scrcpy server, Dec 13 2026)
--------------------------------------------------------------------------
The y700 web gateway's scrcpy-server (3.3.4 "web" fork, started with
ws_audio_warmup=true) already owns the tablet's Android playback-capture
policy, so game audio is routed *only* to it - a second independent capture
gets silence.  We therefore tap the same audio endpoint the browser viewer
uses, through the gateway's proxy (no new process on the tablet, nothing
restarted, video socket untouched):

  ws://127.0.0.1:8000/?action=proxy-adb&remote=tcp:8886&udid=<serial>
      &path=/audio?mode=combined&channels=1&bitrate=64000   (same params as the web viewer)

  msg 0 : "scrcpy_audio_initial" u8 ver, u8 codec(1=AAC), u16 pad, u32 rate,
          u8 channels, u8 flags, u16 pad, u32 bitrate, u32 cfg_len, cfg
  msg n : i64 pts_us, u32 size, payload (pts -1 = AudioSpecificConfig)
          payload = raw AAC-LC frame (48 kHz mono, 1024 samples)

Each raw frame gets an ADTS header and goes into ffmpeg, which decodes and
resamples to the 3DS NDSP format: 32728 Hz, s16le, MONO (v0.1.9; the tablet
stream is already mono, stereo just duplicated it - legacy 3DS builds still get
stereo). The bridge cuts that into fixed chunks (2048 frames = 4096 bytes mono /
8192 stereo = 62.6 ms = exactly one 3DS wavebuf, 3ds/source/audio.c).
"""

from __future__ import annotations

import asyncio
import logging
import os
import struct
from typing import AsyncIterator, Optional
from urllib.parse import parse_qsl, quote, urlencode, urlparse, urlunparse

log = logging.getLogger("a3ds.audio")

AUDIO_MAGIC = b"scrcpy_audio_initial"
WS_CHANNELS = int(os.environ.get("A3DS_AUDIO_WS_CHANNELS", "1"))
WS_BITRATE = int(os.environ.get("A3DS_AUDIO_WS_BITRATE", "64000"))
# 3DS speakers are very quiet and the tablet audio peaks around -11 dBFS (RMS ~ -30 dBFS), so apply
# a fixed make-up gain followed by a look-ahead limiter (never clips; 0 dB = untouched audio).
GAIN_DB = float(os.environ.get("A3DS_AUDIO_GAIN_DB", "9"))
LIMIT = float(os.environ.get("A3DS_AUDIO_LIMIT", "0.95"))
SAMPLE_RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350]


def build_audio_url(base: str, serial: str) -> str:
    sub = urlencode({
        "mode": "combined", "ws_audio_frame_mode": "combined",
        "channels": WS_CHANNELS, "ws_audio_channels": WS_CHANNELS,
        "bitrate": WS_BITRATE, "audio_bit_rate": WS_BITRATE,
    })
    parsed = urlparse(base)
    q = dict(parse_qsl(parsed.query, keep_blank_values=True))
    q.update({"action": "proxy-adb", "remote": "tcp:8886", "udid": serial, "path": "/audio?" + sub})
    return urlunparse(parsed._replace(path=parsed.path or "/", query=urlencode(q, quote_via=quote)))


def parse_initial(msg: bytes) -> dict:
    if not msg.startswith(AUDIO_MAGIC) or len(msg) < len(AUDIO_MAGIC) + 20:
        raise ValueError("bad scrcpy_audio_initial")
    ver, codec, rate, ch, flags, bitrate, cfg_len = struct.unpack_from(
        ">BBxxIBBxxII", msg, len(AUDIO_MAGIC))
    off = len(AUDIO_MAGIC) + 20
    return {"version": ver, "codec": codec, "rate": rate, "channels": ch, "flags": flags,
            "bitrate": bitrate, "config": msg[off:off + cfg_len]}


def asc_params(asc: bytes, rate: int, channels: int):
    """(profile, sampling_freq_index, channel_config) for ADTS from an AudioSpecificConfig."""
    if len(asc) >= 2:
        aot = asc[0] >> 3
        sfi = ((asc[0] & 0x07) << 1) | (asc[1] >> 7)
        chc = (asc[1] >> 3) & 0x0F
        return max(0, aot - 1), sfi, chc
    sfi = SAMPLE_RATES.index(rate) if rate in SAMPLE_RATES else 3
    return 1, sfi, channels


def adts_header(n: int, profile: int, sfi: int, chc: int) -> bytes:
    flen = n + 7
    return bytes([
        0xFF, 0xF1,
        ((profile & 3) << 6) | ((sfi & 0x0F) << 2) | ((chc >> 2) & 1),
        ((chc & 3) << 6) | ((flen >> 11) & 3),
        (flen >> 3) & 0xFF,
        ((flen & 7) << 5) | 0x1F,
        0xFC,
    ])


def audio_filter(out_rate: int) -> str:
    """aresample -> fixed gain -> soft limiter (zero added latency beyond the 5 ms look-ahead)."""
    f = f"aresample={out_rate}"
    if abs(GAIN_DB) > 0.01:
        f += f",volume={GAIN_DB:g}dB,alimiter=limit={LIMIT:g}:attack=5:release=50:level=disabled"
    return f


class TabletAudio:
    """Tablet game audio -> 32728 Hz s16le mono (or legacy stereo) chunks, for one 3DS session."""

    def __init__(self, ws_base: str, serial: str, ffmpeg: str, out_rate: int,
                 chunk_frames: int = 2048, channels: int = 1) -> None:
        self.url = build_audio_url(ws_base, serial)
        self.ffmpeg = ffmpeg
        self.out_rate = out_rate
        self.channels = 1 if channels == 1 else 2
        self.chunk_bytes = chunk_frames * self.channels * 2
        self._ws = None
        self._ff: Optional[asyncio.subprocess.Process] = None
        self._tasks: list = []
        self._closed = False
        self.packets_in = 0
        self.info: dict = {}

    async def start(self) -> None:
        import websockets

        self._ws = await websockets.connect(self.url, max_size=1 << 22, ping_interval=None,
                                            open_timeout=8)
        self.info = parse_initial(await asyncio.wait_for(self._ws.recv(), 5.0))
        if self.info["codec"] != 1:
            raise ValueError(f"unsupported tablet audio codec {self.info['codec']}")
        self._ff = await asyncio.create_subprocess_exec(
            self.ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
            "-fflags", "nobuffer", "-probesize", "32", "-analyzeduration", "0",
            "-f", "aac", "-i", "pipe:0",
            "-af", audio_filter(self.out_rate),
            "-f", "s16le", "-ar", str(self.out_rate), "-ac", str(self.channels),
            "-flush_packets", "1", "pipe:1",
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        self._tasks.append(asyncio.create_task(self._pump()))
        self._tasks.append(asyncio.create_task(self._ff_err()))
        log.info("tablet audio started: y700 gateway AAC %d Hz x%d @ %d bps -> %d Hz s16le %s, "
                 "%d-byte chunks, filter %s", self.info["rate"], self.info["channels"], self.info["bitrate"],
                 self.out_rate, "mono" if self.channels == 1 else "stereo", self.chunk_bytes,
                 audio_filter(self.out_rate))

    async def _ff_err(self) -> None:
        try:
            assert self._ff and self._ff.stderr
            async for line in self._ff.stderr:
                log.warning("audio ffmpeg: %s", line.decode(errors="replace").strip()[:300])
        except Exception:
            pass

    async def _pump(self) -> None:
        params = asc_params(self.info.get("config", b""), self.info["rate"], self.info["channels"])
        try:
            assert self._ws is not None and self._ff and self._ff.stdin
            async for msg in self._ws:
                if isinstance(msg, str) or len(msg) < 12:
                    continue
                pts, size = struct.unpack_from(">qI", msg)
                payload = msg[12:12 + size]
                if pts == -1:
                    params = asc_params(payload, self.info["rate"], self.info["channels"])
                    continue
                if not payload:
                    continue
                self.packets_in += 1
                if payload[0] == 0xFF and (payload[1] & 0xF0) == 0xF0:
                    self._ff.stdin.write(payload)  # already ADTS
                else:
                    self._ff.stdin.write(adts_header(len(payload), *params) + payload)
                await self._ff.stdin.drain()
            if not self._closed:
                log.warning("tablet audio websocket closed")
        except asyncio.CancelledError:
            raise
        except Exception as e:
            if not self._closed:
                log.warning("tablet audio pump ended: %s", e)
        finally:
            try:
                if self._ff and self._ff.stdin:
                    self._ff.stdin.close()
            except Exception:
                pass

    async def chunks(self) -> AsyncIterator[bytes]:
        assert self._ff and self._ff.stdout
        buf = bytearray()
        while True:
            data = await self._ff.stdout.read(16384)
            if not data:
                return
            buf += data
            while len(buf) >= self.chunk_bytes:
                yield bytes(buf[: self.chunk_bytes])
                del buf[: self.chunk_bytes]

    async def stop(self) -> None:
        if self._closed:
            return
        self._closed = True
        for t in self._tasks:
            t.cancel()
        self._tasks = []
        ws, self._ws = self._ws, None
        if ws is not None:
            try:
                await asyncio.wait_for(ws.close(), 2.0)
            except Exception:
                pass
        if self._ff is not None:
            if self._ff.returncode is None:
                try:
                    self._ff.kill()
                except ProcessLookupError:
                    pass
            try:
                await asyncio.wait_for(self._ff.wait(), 2.0)
            except Exception:
                pass
            self._ff = None
        log.info("tablet audio stopped (%d AAC packets received)", self.packets_in)
