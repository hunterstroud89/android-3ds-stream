"""TCP server that talks the A3DS wire protocol to New 3DS XL clients."""

from __future__ import annotations

import asyncio
import os
import logging
import struct
import sys
import time
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_protocol.framing import (  # noqa: E402
    PacketType,
    pack_frame,
    FrameReader,
)

from .config import BridgeConfig
from .input_mapper import GamepadSession, parse_input_packet, touch_to_inject_msg
from .transcoder import Transcoder, silence_pcm
from .y700_client import Y700Client, parse_sps_size, wake_messages

log = logging.getLogger("a3ds.server")

MAX_PENDING_OUT = 256 * 1024  # drop video beyond this (slow Wi-Fi) until next keyframe
BACKLOG_LOG_MIN = 48 * 1024   # log write-buffer size when it grows past this
BACKLOG_LOG_EVERY = 2.0       # ... at most this often (seconds)


def nal_type(nal: bytes) -> int:
    off = 4 if nal[:4] == b"\x00\x00\x00\x01" else (3 if nal[:3] == b"\x00\x00\x01" else -1)
    if off < 0 or len(nal) <= off:
        return -1
    return nal[off] & 0x1F


_LAST_KEY_REQUEST = 0.0
_CONFIG: bytes = b""  # cached tablet SPS+PPS (Annex-B), shared by all sessions


def _config_path(cfg: BridgeConfig) -> str:
    return os.path.join(cfg.state_dir, "h264-config.bin")


def load_config_cache(cfg: BridgeConfig) -> None:
    global _CONFIG
    try:
        with open(_config_path(cfg), "rb") as f:
            data = f.read()
        if nal_type(data) == 7:
            _CONFIG = data
            log.info("loaded cached tablet SPS/PPS (%d bytes)", len(data))
    except OSError:
        pass


def store_config(cfg: BridgeConfig, data: bytes) -> None:
    global _CONFIG
    if data == _CONFIG:
        return
    _CONFIG = data
    try:
        os.makedirs(cfg.state_dir, exist_ok=True)
        with open(_config_path(cfg), "wb") as f:
            f.write(data)
    except OSError as e:
        log.debug("cannot cache SPS/PPS: %s", e)


class ClientSession:
    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter,
                 cfg: BridgeConfig) -> None:
        self.reader = reader
        self.writer = writer
        self.cfg = cfg
        self.frames = FrameReader()
        self.gamepad = GamepadSession()
        self.transcoder = Transcoder(cfg)
        self.y700: Optional[Y700Client] = None
        self.mode = 0
        self.mute = False
        self._closed = False
        self._bytes_out = 0
        self._frames = 0
        self._last_fps_t = time.monotonic()
        self._stream_w = 1280
        self._stream_h = 800
        self._touch_down = False
        self._touch_last = (0, 0)
        self._last_report = b""
        self._last_report_t = 0.0
        self._need_key = True
        self._synced = False  # tablet video: waiting for first IDR
        self._pad_ready = False
        self._tasks: list = []
        self._dropped = 0          # video NALs skipped while waiting for a keyframe
        self._need_key_events = 0
        self._last_backlog_log = 0.0
        self._max_idr = 0

    async def send_packet(self, ptype: int, payload: bytes = b"", flags: int = 0) -> None:
        if self._closed:
            return
        data = pack_frame(ptype, payload, flags)
        self.writer.write(data)
        await self.writer.drain()
        self._bytes_out += len(data)

    async def run(self) -> None:
        peer = self.writer.get_extra_info("peername")
        log.info("3DS client connected: %s", peer)
        await self.send_packet(PacketType.HELLO, b"a3ds-bridge/0.1.7")
        await self.transcoder.start(self.mode)

        self.y700 = Y700Client(self.cfg.y700_ws, self.cfg.y700_serial)
        self._tasks = [
            asyncio.create_task(self._y700_loop()),
            asyncio.create_task(self._video_out_loop()),
            asyncio.create_task(self._telemetry_loop()),
        ]
        if self.cfg.send_silence:
            self._tasks.append(asyncio.create_task(self._audio_loop()))

        try:
            while not self._closed:
                chunk = await self.reader.read(65536)
                if not chunk:
                    break
                self.frames.feed(chunk)
                while True:
                    got = self.frames.next_frame()
                    if got is None:
                        break
                    ptype, _flags, payload = got
                    await self._handle(ptype, payload)
        except (asyncio.CancelledError, ConnectionResetError, BrokenPipeError):
            pass
        except Exception as e:  # malformed frame etc.
            log.warning("client error: %s", e)
        finally:
            self._closed = True
            for t in self._tasks:
                t.cancel()
            await self.transcoder.stop()
            if self.y700:
                try:
                    if self._pad_ready:
                        await self.y700.send_control(self.gamepad.destroy_msg())
                except Exception:
                    pass
                await self.y700.close()
            self.writer.close()
            try:
                await self.writer.wait_closed()
            except Exception:
                pass
            log.info("3DS client disconnected: %s", peer)

    # ---- tablet side -------------------------------------------------

    async def _y700_loop(self) -> None:
        assert self.y700 is not None
        while not self._closed:
            try:
                await self.y700.connect()
                await self.y700.run_video(self._on_y700_video, self._on_y700_ready)
                log.warning("y700 stream ended - reconnecting")
            except asyncio.CancelledError:
                raise
            except Exception as e:
                log.warning("y700 connection error: %s - retry in 2s", e)
            self._pad_ready = False
            self.y700.ready = False
            await self.y700.close()
            await asyncio.sleep(2.0)

    async def _on_y700_ready(self) -> None:
        self._synced = False
        self._spawn(self._keyframe_watchdog(1.0))
        self._tasks.append(asyncio.create_task(self._create_pad()))

    def _spawn(self, coro) -> None:
        t = asyncio.create_task(coro)
        self._tasks.append(t)

    async def _keyframe_watchdog(self, delay: float) -> None:
        """The tablet encoder only emits an IDR when the screen changes (every
        ~1-4 s while animating, never while static or asleep), and SPS/PPS only
        on encoder start.  If no IDR shows up soon after we (re)started ffmpeg,
        make the encoder restart so it emits SPS+IDR right away."""
        global _LAST_KEY_REQUEST
        await asyncio.sleep(delay)
        if self._closed or self._synced or not self.y700 or not self.y700.ready:
            return
        now = time.monotonic()
        if now - _LAST_KEY_REQUEST < 4.0:
            await asyncio.sleep(4.0 - (now - _LAST_KEY_REQUEST))
            if self._closed or self._synced or not self.y700 or not self.y700.ready:
                return
        _LAST_KEY_REQUEST = time.monotonic()
        log.info("no IDR yet - waking tablet + asking encoder for a fresh keyframe")
        try:
            # a sleeping tablet produces no frames at all; wake it first
            await self.y700.send_control(wake_messages()[0])
            await self.y700.send_control(wake_messages()[1])
            await asyncio.sleep(0.4)
            await self.y700.request_config()
        except Exception as e:
            log.warning("keyframe request failed: %s", e)

    async def _create_pad(self) -> None:
        # the web gateway also waits ~600 ms before creating the UHID device
        await asyncio.sleep(0.7)
        if self._closed or not self.y700 or not self.y700.ready:
            return
        await self.y700.send_control(self.gamepad.destroy_msg())
        await self.y700.send_control(self.gamepad.create_msg())
        self._pad_ready = True
        self._last_report = b""
        log.info("UHID gamepad created (id %d)", self.gamepad.hid_id)

    async def _on_y700_video(self, nal: bytes) -> None:
        t = nal_type(nal)
        if t == 7:
            store_config(self.cfg, nal)
            dims = parse_sps_size(nal)
            if dims and dims != (self._stream_w, self._stream_h):
                self._stream_w, self._stream_h = dims
                log.info("tablet stream size %dx%d", *dims)
            await self.transcoder.write_h264(nal)
            return
        if t == 5:
            if not _CONFIG:
                return  # cannot decode without SPS/PPS; the watchdog will ask for them
            if not self._synced:
                self._synced = True
                log.info("tablet video: first IDR")
            if _CONFIG:  # tablet never repeats SPS/PPS in band
                await self.transcoder.write_h264(_CONFIG)
        elif not self._synced:
            return  # P-frame before any IDR: cannot decode
        await self.transcoder.write_h264(nal)

    # ---- 3DS side ----------------------------------------------------

    async def _video_out_loop(self) -> None:
        # (re)attach whenever the transcoder is restarted (mode change)
        try:
            while not self._closed:
                proc_gen = self.transcoder.read_annex_b_chunks()
                try:
                    async for nal in proc_gen:
                        if self._closed:
                            return
                        t = nal_type(nal)
                        pending = self.writer.transport.get_write_buffer_size()
                        now = time.monotonic()
                        if pending >= BACKLOG_LOG_MIN and now - self._last_backlog_log >= BACKLOG_LOG_EVERY:
                            self._last_backlog_log = now
                            log.info("3DS backlog: write buffer %d KB (limit %d KB, dropped %d)",
                                     pending // 1024, MAX_PENDING_OUT // 1024, self._dropped)
                        if t == 5 and len(nal) > self._max_idr:
                            self._max_idr = len(nal)
                            log.info("IDR size %d bytes (max so far)", len(nal))
                        if pending > MAX_PENDING_OUT and not self._need_key:
                            # 3DS is not draining fast enough: skip to the next keyframe
                            self._need_key = True
                            self._need_key_events += 1
                            log.warning("write buffer %d KB > %d KB: dropping video until next "
                                        "keyframe (event #%d)", pending // 1024,
                                        MAX_PENDING_OUT // 1024, self._need_key_events)
                        if self._need_key:
                            if t in (7, 8, 5):
                                if t == 7 and pending <= MAX_PENDING_OUT // 2:
                                    self._need_key = False
                                    log.info("backlog cleared (%d KB): resuming at keyframe, "
                                             "%d NALs dropped", pending // 1024, self._dropped)
                                    self._dropped = 0
                            else:
                                self._dropped += 1
                                continue
                        await self.send_packet(PacketType.VIDEO, nal)
                        if t in (1, 5):
                            self._frames += 1
                except AssertionError:
                    pass
                await asyncio.sleep(0.2)
        except asyncio.CancelledError:
            raise
        except Exception as e:
            log.debug("video out ended: %s", e)

    async def _audio_loop(self) -> None:
        """Optional PCM silence (A3DS_SILENCE=1); real tablet audio is not wired yet."""
        frames = max(1, self.cfg.audio_rate // 50)
        chunk = silence_pcm(frames, self.cfg.audio_rate)
        try:
            while not self._closed:
                if not self.mute:
                    await self.send_packet(PacketType.AUDIO, chunk)
                await asyncio.sleep(0.02)
        except asyncio.CancelledError:
            raise
        except Exception:
            pass

    async def _telemetry_loop(self) -> None:
        try:
            while not self._closed:
                now = time.monotonic()
                dt = now - self._last_fps_t
                fps = (self._frames / dt) if dt > 0 else 0.0
                bps = int((self._bytes_out * 8) / dt) if dt > 0 else 0
                self._frames = 0
                self._bytes_out = 0
                self._last_fps_t = now
                tablet_up = 1 if (self.y700 and self.y700.ready) else 0
                payload = struct.pack(
                    "<IIIHHBB14s",
                    int(fps * 100),
                    bps,
                    self.cfg.audio_rate,
                    self.transcoder.width,
                    self.transcoder.height,
                    tablet_up,
                    1 if (self.cfg.send_silence and not self.mute) else 0,
                    b"\x00" * 14,
                )
                await self.send_packet(PacketType.TELEMETRY, payload)
                await asyncio.sleep(1.0)
        except asyncio.CancelledError:
            raise
        except Exception:
            pass

    async def _handle_input(self, payload: bytes) -> None:
        y = self.y700
        if not y or not y.ready:
            return
        try:
            pkt = parse_input_packet(payload)
        except ValueError:
            return
        if self._pad_ready:
            msg = self.gamepad.input_from_packet(payload)
            now = time.monotonic()
            if msg != self._last_report or now - self._last_report_t > 1.0:
                self._last_report = msg
                self._last_report_t = now
                await y.send_control(msg)
        # absolute touch (bottom screen as a touchpad over the whole tablet)
        if pkt["touchpad"]:
            w, h = self._stream_w, self._stream_h
            if pkt["touch_active"]:
                x = pkt["touch_x"] * w // 320
                yy = pkt["touch_y"] * h // 240
                self._touch_last = (x, yy)
                action = 2 if self._touch_down else 0
                self._touch_down = True
                await y.send_control(touch_to_inject_msg(action, x, yy, w, h))
            elif self._touch_down:
                self._touch_down = False
                x, yy = self._touch_last
                await y.send_control(touch_to_inject_msg(1, x, yy, w, h))
        elif self._touch_down:
            self._touch_down = False
            x, yy = self._touch_last
            await y.send_control(touch_to_inject_msg(1, x, yy, self._stream_w, self._stream_h))

    async def _handle(self, ptype: int, payload: bytes) -> None:
        if ptype == PacketType.INPUT:
            await self._handle_input(payload)
        elif ptype == PacketType.LOG:
            log.info("[3DS] %s", payload[:400].decode("utf-8", "replace").rstrip("\0\n"))
        elif ptype == PacketType.TOUCH:
            pass  # absolute touch is derived from INPUT with real stream dimensions
        elif ptype == PacketType.CONTROL and payload:
            opcode = payload[0]
            arg0 = payload[1] if len(payload) > 1 else 0
            if opcode == 0:  # set video mode: 0 Fit, 1 Fill, 2 Wide
                if arg0 != self.mode:
                    self.mode = arg0 if arg0 in (0, 1, 2) else 0
                    self._need_key = True
                    log.info("video mode -> %d: waiting for keyframe", self.mode)
                    await self.transcoder.start(self.mode)
                    self._synced = False  # new ffmpeg needs an IDR to start
                    self._spawn(self._keyframe_watchdog(0.6))
            elif opcode == 1:  # mute
                self.mute = bool(arg0)


async def run_server(cfg: BridgeConfig) -> None:
    load_config_cache(cfg)
    live: set = set()  # strong refs: the loop only holds tasks weakly

    async def _on_client(
        reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        task = asyncio.current_task()
        if task is not None:
            live.add(task)
        try:
            session = ClientSession(reader, writer, cfg)
            await session.run()
        finally:
            if task is not None:
                live.discard(task)

    server = await asyncio.start_server(_on_client, cfg.listen_host, cfg.listen_port)
    addrs = ", ".join(str(s.getsockname()) for s in server.sockets or [])
    log.info("A3DS bridge listening on %s (y700=%s)", addrs, cfg.y700_ws)
    async with server:
        await server.serve_forever()
