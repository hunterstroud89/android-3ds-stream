from __future__ import annotations

import os
from dataclasses import dataclass


@dataclass
class BridgeConfig:
    listen_host: str = "0.0.0.0"
    listen_port: int = 8005
    y700_ws: str = "ws://127.0.0.1:8000"
    y700_serial: str = "HA29DDZL"
    video_width: int = 400
    video_height: int = 240
    wide_width: int = 800
    bitrate: str = "1500k"
    bufsize: str = "500k"  # VBV ~0.33 s of bitrate: keeps every IDR < ~64 KB
    gop_seconds: int = 2   # keyframe every 2 s (fewer big IDRs than 1 s)
    fps: int = 30
    audio_rate: int = 32728
    ffmpeg: str = "ffmpeg"
    send_silence: bool = False  # real tablet audio is not wired yet
    state_dir: str = "/var/lib/a3ds-bridge"  # caches the tablet H.264 SPS/PPS

    @classmethod
    def from_env(cls) -> "BridgeConfig":
        return cls(
            listen_host=os.environ.get("A3DS_LISTEN_HOST", "0.0.0.0"),
            listen_port=int(os.environ.get("A3DS_LISTEN_PORT", "8005")),
            y700_ws=os.environ.get("A3DS_Y700_WS", "ws://127.0.0.1:8000"),
            y700_serial=os.environ.get("A3DS_Y700_SERIAL", "HA29DDZL"),
            video_width=int(os.environ.get("A3DS_WIDTH", "400")),
            video_height=int(os.environ.get("A3DS_HEIGHT", "240")),
            wide_width=int(os.environ.get("A3DS_WIDE_WIDTH", "800")),
            bitrate=os.environ.get("A3DS_BITRATE", "1500k"),
            bufsize=os.environ.get("A3DS_BUFSIZE", "500k"),
            gop_seconds=int(os.environ.get("A3DS_GOP_SECONDS", "2")),
            fps=int(os.environ.get("A3DS_FPS", "30")),
            audio_rate=int(os.environ.get("A3DS_AUDIO_RATE", "32728")),
            ffmpeg=os.environ.get("A3DS_FFMPEG", "ffmpeg"),
            send_silence=os.environ.get("A3DS_SILENCE", "0") == "1",
            state_dir=os.environ.get("A3DS_STATE_DIR", "/var/lib/a3ds-bridge"),
        )
