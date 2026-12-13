# A3DS NUC Bridge

Lightweight service for Hunter's Proxmox NUC (`192.168.1.100`). Sits beside the existing `y700` Docker container (`ws-scrcpy` on `127.0.0.1:8000`) without touching USB or restarting `y700`.

## What it does

1. Connects to the y700 WebSocket H.264 stream.
2. Transcodes via `ffmpeg` to **400×240** (or **800×240** wide) H.264 Constrained Baseline, level 3.1, `-bf 0`, zerolatency, ~1.5 Mbit/s, 30 fps.
3. Streams framed `VIDEO` / `AUDIO` / `TELEMETRY` packets to the New 3DS XL client on TCP **8005**.
4. Receives 3DS `INPUT` / `TOUCH` packets and injects scrcpy **UHID** gamepad messages (`UHID_CREATE=12`, `UHID_INPUT=13`, `UHID_DESTROY=14`) plus optional touch events back into y700.

## Deploy on the NUC (what is actually running)

See [deploy/README.md](deploy/README.md): a systemd service, host Python 3 + vendored websockets + static ffmpeg (Docker's default seccomp profile on Proxmox breaks asyncio).

## Quick start (Docker, host networking - not usable on the NUC)

```bash
cd /path/to/android-3ds-stream
docker compose -f bridge/docker-compose.yml up -d --build
```

Or without Compose:

```bash
docker build -f bridge/Dockerfile -t a3ds-bridge .
docker run --rm --network host \
  -e A3DS_Y700_WS=ws://127.0.0.1:8000 \
  a3ds-bridge
```

## Local (no Docker)

```bash
pip install -r bridge/requirements.txt
PYTHONPATH=bridge/src:shared/python python -m a3ds_bridge.main -v
```

## Environment

| Variable | Default | Meaning |
|----------|---------|---------|
| `A3DS_LISTEN_PORT` | `8005` | TCP port for the 3DS client |
| `A3DS_Y700_WS` | `ws://127.0.0.1:8000` | Existing ws-scrcpy endpoint |
| `A3DS_Y700_SERIAL` | `HA29DDZL` | Optional `udid` query for proxy URLs |
| `A3DS_BITRATE` | `1500k` | Target video bitrate |
| `A3DS_STATE_DIR` | `/var/lib/a3ds-bridge` | Caches the tablet H.264 SPS/PPS |
| `A3DS_FPS` | `30` | Output frame rate |
| `A3DS_AUDIO_RATE` | `32728` | PCM rate (3DS DSP native) |

## Tests

```bash
pip install -r bridge/requirements.txt
PYTHONPATH=shared/python pytest bridge/tests -q
```
