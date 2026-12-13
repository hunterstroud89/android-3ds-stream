"""TCP server that talks the A3DS wire protocol to New 3DS XL clients."""

from __future__ import annotations

import asyncio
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
from .y700_client import Y700Client

log = logging.getLogger("a3ds.server")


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
        self.wide = False
        self.mute = False
        self._closed = False
        self._bytes_out = 0
        self._frames = 0
        self._last_fps_t = time.monotonic()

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
        await self.send_packet(PacketType.HELLO, b"a3ds-bridge/0.1.0")
        await self.transcoder.start(wide=False)

        self.y700 = Y700Client(self.cfg.y700_ws, self.cfg.y700_serial)
        y700_task = asyncio.create_task(self._y700_loop())
        video_task = asyncio.create_task(self._video_out_loop())
        audio_task = asyncio.create_task(self._audio_loop())
        telem_task = asyncio.create_task(self._telemetry_loop())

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
        finally:
            self._closed = True
            for t in (y700_task, video_task, audio_task, telem_task):
                t.cancel()
            await self.transcoder.stop()
            if self.y700:
                # destroy UHID device
                try:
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

    async def _y700_loop(self) -> None:
        assert self.y700 is not None
        while not self._closed:
            try:
                await self.y700.connect()
                await self.y700.send_control(self.gamepad.create_msg())
                await self.y700.run_video(self._on_y700_video)
            except asyncio.CancelledError:
                raise
            except Exception as e:
                log.warning("y700 connection error: %s — retry in 2s", e)
                await asyncio.sleep(2.0)

    async def _on_y700_video(self, nal: bytes) -> None:
        await self.transcoder.write_h264(nal)

    async def _video_out_loop(self) -> None:
        try:
            async for nal in self.transcoder.read_annex_b_chunks():
                if self._closed:
                    break
                await self.send_packet(PacketType.VIDEO, nal)
                self._frames += 1
        except asyncio.CancelledError:
            raise
        except Exception as e:
            log.debug("video out ended: %s", e)

    async def _audio_loop(self) -> None:
        """Emit silence PCM at DSP rate until real audio is wired."""
        # ~20ms of stereo s16le @ 32728 Hz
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
                payload = struct.pack(
                    "<IIIHHBB14s",
                    int(fps * 100),
                    bps,
                    self.cfg.audio_rate,
                    self.transcoder.width,
                    self.transcoder.height,
                    1 if self.y700 else 0,
                    0 if self.mute else 1,
                    b"\x00" * 14,
                )
                await self.send_packet(PacketType.TELEMETRY, payload)
                await asyncio.sleep(1.0)
        except asyncio.CancelledError:
            raise
        except Exception:
            pass

    async def _handle(self, ptype: int, payload: bytes) -> None:
        if ptype == PacketType.INPUT:
            if self.y700:
                msg = self.gamepad.input_from_packet(payload)
                await self.y700.send_control(msg)
                # optional touchpad absolute touch from INPUT packet
                try:
                    pkt = parse_input_packet(payload)
                except ValueError:
                    return
                if pkt["touchpad"] and pkt["touch_active"]:
                    # map 320x240 touch to tablet 1600x2560-ish; use telemetry size later
                    tw, th = 1600, 2560
                    x = int(pkt["touch_x"] * tw / 320)
                    y = int(pkt["touch_y"] * th / 240)
                    await self.y700.send_control(
                        touch_to_inject_msg(2, x, y, tw, th)
                    )
        elif ptype == PacketType.TOUCH:
            if self.y700 and len(payload) >= 12:
                action = payload[0]
                x = int.from_bytes(payload[2:4], "little")
                y = int.from_bytes(payload[4:6], "little")
                pressure = int.from_bytes(payload[6:8], "little")
                sw = int.from_bytes(payload[8:10], "little") or 1600
                sh = int.from_bytes(payload[10:12], "little") or 2560
                await self.y700.send_control(
                    touch_to_inject_msg(action, x, y, sw, sh, pressure)
                )
        elif ptype == PacketType.CONTROL and payload:
            opcode = payload[0]
            arg0 = payload[1] if len(payload) > 1 else 0
            if opcode == 0:  # set video mode
                self.wide = arg0 == 2
                await self.transcoder.start(wide=self.wide)
            elif opcode == 1:  # mute
                self.mute = bool(arg0)


async def run_server(cfg: BridgeConfig) -> None:
    async def _on_client(
        reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        session = ClientSession(reader, writer, cfg)
        await session.run()

    server = await asyncio.start_server(_on_client, cfg.listen_host, cfg.listen_port)
    addrs = ", ".join(str(s.getsockname()) for s in server.sockets or [])
    log.info("A3DS bridge listening on %s (y700=%s)", addrs, cfg.y700_ws)
    async with server:
        await server.serve_forever()
