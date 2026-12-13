"""Client for the existing y700 / ws-scrcpy WebSocket stream.

Does not touch USB or restart the y700 container. Connects to the local
ws-scrcpy HTTP/WS endpoint (default ws://127.0.0.1:8000) and:

- consumes binary video frames (raw Annex-B or length-prefixed H.264)
- sends scrcpy control messages (UHID + optional touch) on the control channel

ws-scrcpy URL shapes vary; we support:
  A3DS_Y700_WS=ws://127.0.0.1:8000
  A3DS_Y700_SERIAL=<adb serial>  → appends common proxy query params
"""

from __future__ import annotations

import asyncio
import logging
import struct
from typing import Awaitable, Callable, Optional
from urllib.parse import quote, urlencode, urlparse, urlunparse, parse_qsl

log = logging.getLogger("a3ds.y700")

OnVideo = Callable[[bytes], Awaitable[None]]


def build_ws_url(base: str, serial: str = "") -> str:
    if not serial:
        return base
    parsed = urlparse(base)
    q = dict(parse_qsl(parsed.query, keep_blank_values=True))
    if "action" not in q:
        q["action"] = "proxy-adb"
    if "remote" not in q:
        q["remote"] = "tcp:8886"
    if "udid" not in q:
        q["udid"] = serial
    return urlunparse(parsed._replace(query=urlencode(q, quote_via=quote)))


class Y700Client:
    def __init__(self, ws_url: str, serial: str = "") -> None:
        self.ws_url = build_ws_url(ws_url, serial)
        self._ws = None
        self._control_ws = None
        self._running = False

    async def connect(self) -> None:
        try:
            import websockets
        except ImportError as e:
            raise RuntimeError("websockets package required") from e
        log.info("connecting to y700 at %s", self.ws_url)
        self._ws = await websockets.connect(self.ws_url, max_size=8 * 1024 * 1024)
        self._running = True

    async def close(self) -> None:
        self._running = False
        if self._ws is not None:
            await self._ws.close()
            self._ws = None

    async def send_control(self, payload: bytes) -> None:
        if self._ws is None:
            return
        # Prefer binary control frames; ws-scrcpy also accepts typed envelopes.
        await self._ws.send(payload)

    async def run_video(self, on_video: OnVideo) -> None:
        """Read WS messages and forward H.264 payloads to on_video."""
        assert self._ws is not None
        async for message in self._ws:
            if not self._running:
                break
            if isinstance(message, str):
                continue
            data = bytes(message)
            for nal in extract_h264_payloads(data):
                await on_video(nal)


def extract_h264_payloads(data: bytes) -> list[bytes]:
    """Best-effort extract Annex-B NAL blobs from ws-scrcpy / scrcpy frames."""
    if not data:
        return []
    # Already Annex-B
    if data.startswith(b"\x00\x00\x00\x01") or data.startswith(b"\x00\x00\x01"):
        return [data]
    # scrcpy packet: 12-byte header (pts + flags) + payload in some versions
    if len(data) > 12 and (
        data[12:16] == b"\x00\x00\x00\x01" or data[12:15] == b"\x00\x00\x01"
    ):
        return [data[12:]]
    # length-prefixed (4 BE) chunk
    out: list[bytes] = []
    i = 0
    while i + 4 <= len(data):
        (n,) = struct.unpack_from(">I", data, i)
        i += 4
        if n == 0 or i + n > len(data):
            # fallback: treat whole buffer as opaque H.264
            if not out and (
                b"\x00\x00\x01" in data
            ):
                return [data]
            break
        chunk = data[i : i + n]
        i += n
        out.append(chunk)
    return out if out else ([data] if len(data) > 16 else [])
