"""Client for the live y700 ws-scrcpy server (Docker container y700, :8000).

Verified against the running server (Dec 13 2026):

  ws://127.0.0.1:8000/?action=proxy-adb&remote=tcp%3A8886&udid=<serial>

* Server first sends "scrcpy_initial" (device info), then - once the client
  sends SETUP (type 101 + 35-byte VideoSettings) - one binary WS message per
  H.264 NAL, Annex-B with a 4 byte start code. "scrcpy_message" frames are
  device messages (clipboard etc.) and are ignored.
* We send the *same* settings the web gateway forces on every browser client
  (5.5 Mbit/s, 60 fps, I-frame interval 2, bounds 1280x1280), so joining does
  not make the shared tablet encoder restart and the iPhone viewer is not
  disturbed.
* Control messages share the same socket: UHID gamepad (12/13/14), touch (2).
"""

from __future__ import annotations

import asyncio
import logging
import struct
from typing import Awaitable, Callable, Optional
from urllib.parse import quote, urlencode, urlparse, urlunparse, parse_qsl

log = logging.getLogger("a3ds.y700")

OnVideo = Callable[[bytes], Awaitable[None]]

MAGIC_INITIAL = b"scrcpy_initial"
MAGIC_MESSAGE = b"scrcpy_message"

SETUP_BITRATE = 5_500_000
SETUP_FPS = 60
SETUP_IFRAME = 2
SETUP_BOUNDS = 1280


def build_setup_message() -> bytes:
    """TYPE_CHANGE_STREAM_PARAMETERS (101) + VideoSettings (35 bytes, big-endian)."""
    vs = struct.pack(
        ">iibhhhhhhbbi",
        SETUP_BITRATE, SETUP_FPS, SETUP_IFRAME,
        SETUP_BOUNDS, SETUP_BOUNDS,   # bounds w/h
        0, 0, 0, 0,                   # crop l/t/r/b
        0,                            # sendFrameMeta
        -1,                           # lockedVideoOrientation
        0,                            # displayId
    ) + struct.pack(">ii", 0, 0)      # codecOptions len, encoderName len
    assert len(vs) == 35
    return bytes([101]) + vs


def wake_messages() -> list:
    """KEYCODE_WAKEUP (224) down+up, like the web gateway does on connect."""
    return [struct.pack(">bbiii", 0, action, 224, 0, 0) for action in (0, 1)]


def build_ws_url(base: str, serial: str = "") -> str:
    if not serial:
        return base
    parsed = urlparse(base)
    q = dict(parse_qsl(parsed.query, keep_blank_values=True))
    q.setdefault("action", "proxy-adb")
    q.setdefault("remote", "tcp:8886")
    q.setdefault("udid", serial)
    return urlunparse(parsed._replace(path=parsed.path or "/", query=urlencode(q, quote_via=quote)))


class Y700Client:
    def __init__(self, ws_url: str, serial: str = "") -> None:
        self.ws_url = build_ws_url(ws_url, serial)
        self._ws = None
        self._running = False
        self.ready = False  # initial info received and setup sent

    async def connect(self) -> None:
        import websockets

        log.info("connecting to y700 at %s", self.ws_url)
        self._ws = await websockets.connect(
            self.ws_url, max_size=8 * 1024 * 1024, ping_interval=None, open_timeout=8
        )
        self._running = True
        self.ready = False

    async def close(self) -> None:
        self._running = False
        self.ready = False
        ws, self._ws = self._ws, None
        if ws is not None:
            try:
                await ws.close()
            except Exception:
                pass

    async def send_control(self, payload: bytes) -> None:
        ws = self._ws
        if ws is None or not self.ready:
            return
        await ws.send(payload)

    async def request_config(self) -> None:
        """Make the tablet encoder re-emit SPS/PPS.

        The tablet only sends SPS/PPS when its encoder (re)starts, never in
        band, so a late joiner cannot decode.  A SETUP that differs from the
        running one (here: bitrate -100 kbps) restarts the encoder; sending
        the normal SETUP again right after puts the settings back.  Only used
        when no cached SPS/PPS exists.
        """
        ws = self._ws
        if ws is None:
            return
        alt = bytearray(build_setup_message())
        struct.pack_into(">i", alt, 1, SETUP_BITRATE - 100_000)
        await ws.send(bytes(alt))
        await asyncio.sleep(1.2)
        await ws.send(build_setup_message())

    async def run_video(self, on_video: OnVideo,
                        on_ready: Optional[Callable[[], Awaitable[None]]] = None) -> None:
        """Read WS messages; send SETUP once; forward each H.264 NAL to on_video."""
        assert self._ws is not None
        setup_sent = False
        async for message in self._ws:
            if not self._running:
                break
            if isinstance(message, str):
                continue
            data = bytes(message)
            if data.startswith(MAGIC_INITIAL):
                if not setup_sent:
                    setup_sent = True
                    await self._ws.send(build_setup_message())
                    for w in wake_messages():
                        await self._ws.send(w)
                    self.ready = True
                    log.info("y700 initial info received, stream setup sent")
                    if on_ready:
                        await on_ready()
                continue
            if data.startswith(MAGIC_MESSAGE):
                continue
            if len(data) > 4:
                await on_video(data)


def parse_sps_size(nal: bytes) -> Optional[tuple]:
    """Return (width, height) from an H.264 SPS NAL (start code optional), or None."""
    if nal.startswith(b"\x00\x00\x00\x01"):
        nal = nal[4:]
    elif nal.startswith(b"\x00\x00\x01"):
        nal = nal[3:]
    if not nal or (nal[0] & 0x1F) != 7:
        return None
    rbsp = bytearray()
    zeros = 0
    for b in nal[1:]:  # strip emulation prevention bytes
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        rbsp.append(b)
        zeros = zeros + 1 if b == 0 else 0
    pos = 0

    def bit() -> int:
        nonlocal pos
        v = (rbsp[pos >> 3] >> (7 - (pos & 7))) & 1
        pos += 1
        return v

    def bits(n: int) -> int:
        v = 0
        for _ in range(n):
            v = (v << 1) | bit()
        return v

    def ue() -> int:
        z = 0
        while bit() == 0:
            z += 1
            if z > 32:
                raise ValueError("bad ue")
        return (1 << z) - 1 + bits(z)

    def se() -> int:
        k = ue()
        return (k + 1) // 2 if k & 1 else -(k // 2)

    try:
        profile = bits(8)
        bits(16)  # constraint flags + level
        ue()  # sps id
        chroma = 1
        if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
            chroma = ue()
            if chroma == 3:
                bit()
            ue()
            ue()
            bit()
            if bit():
                for i in range(8 if chroma != 3 else 12):
                    if bit():
                        size = 16 if i < 6 else 64
                        last = nxt = 8
                        for _ in range(size):
                            if nxt != 0:
                                nxt = (last + se() + 256) % 256
                            last = last if nxt == 0 else nxt
        ue()  # log2_max_frame_num
        poc = ue()
        if poc == 0:
            ue()
        elif poc == 1:
            bit()
            se()
            se()
            for _ in range(ue()):
                se()
        ue()
        bit()
        mbs_w = ue() + 1
        map_h = ue() + 1
        frame_mbs_only = bit()
        if not frame_mbs_only:
            bit()
        bit()
        w = mbs_w * 16
        h = map_h * 16 * (2 - frame_mbs_only)
        if bit():  # cropping
            cl, cr, ct, cb = ue(), ue(), ue(), ue()
            if chroma == 0 or chroma == 3:
                cx, cy = 1, 1
            elif chroma == 1:
                cx, cy = 2, 2
            else:
                cx, cy = 2, 1
            cy *= (2 - frame_mbs_only)
            w -= (cl + cr) * cx
            h -= (ct + cb) * cy
        return w, h
    except (IndexError, ValueError):
        return None
