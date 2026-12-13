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
    # v0.1.9: every mode streams 800x240 (the New 3DS XL panel's 800 columns),
    # Lanczos-scaled + light CAS sharpening so small in-game text is readable.
    sharpen: float = 0.30  # ffmpeg cas strength (0 = off)
    bitrate: str = "1200k"
    bufsize: str = "300k"  # VBV 0.25 s: small IDR spikes, short sender queue
    gop_seconds: int = 3   # keyframe every 3 s (-g 90): fewer 30-40 KB IDR spikes
    fps: int = 30
    # Pacing: frames closer than this to the previous one are dropped (wall-clock),
    # so the tablet's bursty 60-90 fps output becomes a steady ~30 fps with no
    # duplicate-frame bursts.
    min_frame_gap_ms: float = 24.0
    audio_rate: int = 32728
    ffmpeg: str = "ffmpeg"
    send_silence: bool = False  # PCM silence instead of tablet audio (debug)
    tablet_audio: bool = True   # live tablet game audio via the y700 gateway /audio endpoint
    audio_chunk_frames: int = 2048  # = one 3DS wavebuf (AUDIO_BUF_SAMPLES), 62.6 ms
    # 3DS builds that say "audio=mono" in their hello get mono (4096-byte chunks);
    # older builds keep the stereo stream they expect.
    audio_mono: bool = True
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
            sharpen=float(os.environ.get("A3DS_SHARPEN", "0.30")),
            bitrate=os.environ.get("A3DS_BITRATE", "1200k"),
            bufsize=os.environ.get("A3DS_BUFSIZE", "300k"),
            gop_seconds=int(os.environ.get("A3DS_GOP_SECONDS", "3")),
            min_frame_gap_ms=float(os.environ.get("A3DS_MIN_FRAME_GAP_MS", "24")),
            fps=int(os.environ.get("A3DS_FPS", "30")),
            audio_rate=int(os.environ.get("A3DS_AUDIO_RATE", "32728")),
            ffmpeg=os.environ.get("A3DS_FFMPEG", "ffmpeg"),
            send_silence=os.environ.get("A3DS_SILENCE", "0") == "1",
            tablet_audio=os.environ.get("A3DS_TABLET_AUDIO", "1") == "1",
            audio_chunk_frames=int(os.environ.get("A3DS_AUDIO_CHUNK", "2048")),
            audio_mono=os.environ.get("A3DS_AUDIO_MONO", "1") == "1",
            state_dir=os.environ.get("A3DS_STATE_DIR", "/var/lib/a3ds-bridge"),
        )
