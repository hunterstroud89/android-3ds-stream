from __future__ import annotations

import os
from dataclasses import dataclass


@dataclass
class BridgeConfig:
    listen_host: str = "0.0.0.0"
    listen_port: int = 8005
    y700_ws: str = "ws://127.0.0.1:8000"
    y700_serial: str = ""
    video_width: int = 400
    video_height: int = 240
    wide_width: int = 800
    bitrate: str = "2M"
    fps: int = 30
    audio_rate: int = 32728
    ffmpeg: str = "ffmpeg"

    @classmethod
    def from_env(cls) -> "BridgeConfig":
        return cls(
            listen_host=os.environ.get("A3DS_LISTEN_HOST", "0.0.0.0"),
            listen_port=int(os.environ.get("A3DS_LISTEN_PORT", "8005")),
            y700_ws=os.environ.get("A3DS_Y700_WS", "ws://127.0.0.1:8000"),
            y700_serial=os.environ.get("A3DS_Y700_SERIAL", ""),
            video_width=int(os.environ.get("A3DS_WIDTH", "400")),
            video_height=int(os.environ.get("A3DS_HEIGHT", "240")),
            wide_width=int(os.environ.get("A3DS_WIDE_WIDTH", "800")),
            bitrate=os.environ.get("A3DS_BITRATE", "2M"),
            fps=int(os.environ.get("A3DS_FPS", "30")),
            audio_rate=int(os.environ.get("A3DS_AUDIO_RATE", "32728")),
            ffmpeg=os.environ.get("A3DS_FFMPEG", "ffmpeg"),
        )
