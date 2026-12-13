# Android 3DS Stream

New 3DS XL homebrew (`.cia`) + NUC bridge that streams a Lenovo Legion Y700 (via the existing `y700` / ws-scrcpy stack on Proxmox) with full 3DS button input and **in-app GitHub Releases auto-updating**.

**Version:** `v0.1.9`

### v0.1.9
- **Bottom screen:** top-left `Menu` pill (hamburger) + top-right battery readout, and one big plain dark touch pad (no logo, tablet name, fps counter, clock or Mode button). Touching/dragging inside the pad drives the tablet's touchscreen directly. Idle dim to ~10% after 4 s; the first tap only wakes it. All physical buttons go to the game.
- **Menu:** Resume / Reconnect / Disconnect, Video mode (Fit / Fill / Wide), Sound (now sends CONTROL mute to the bridge), ABXY layout, L/R as triggers, Check updates / Install / Later, Quit app.
- **Top screen:** small translucent `LIVE` pill top-left over the video; 800x240 video in every mode (Lanczos + CAS 0.30, Fit keeps the tablet's exact aspect).
- **Latency:** dedicated TCP receive thread (New 3DS core 2) keeps the 8 KB soc window drained; each decoded frame is copied to each back buffer once.
- **Bridge:** wall-clock frame pacing (no cfr duplicate bursts, steady ~30 fps), GOP 3 s, 1200k / 300k VBV; tablet audio is now mono 32728 Hz s16le (4096-byte chunks, half the bandwidth) with the same +9 dB soft limiter. Pre-v0.1.9 3DS builds keep 400x240 Fit/Fill and stereo audio.

## Install on New 3DS XL (FBI QR)

After `v0.1.0` is tagged and the GitHub Release is published, install with FBI:

**Stable CIA URL (do not rename the asset):**

```text
https://github.com/hunterstroud89/android-3ds-stream/releases/latest/download/android-3ds-stream.cia
```

1. Open **FBI → Remote Install → QR Code** on the 3DS.
2. Encode the URL above as a QR code (any QR generator).
3. Scan / install. Title appears as **NUC Stream**.

On every launch the app checks GitHub Releases for a newer tag and offers to download & install `android-3ds-stream.cia` on the bottom screen (fails soft if offline).

## Layout

| Path | Role |
|------|------|
| `3ds/` | New 3DS XL client (devkitARM / libctru / mvd:STD / ndsp / libcurl+mbedTLS) |
| `bridge/` | Lightweight NUC bridge (ffmpeg + UHID → y700) |
| `shared/` | Wire protocol (C header + Python) |
| `.github/workflows/build-release.yml` | CI + tag releases of `android-3ds-stream.cia` |

## NUC bridge (192.168.1.100)

Runs **alongside** `y700` (`ws-scrcpy` on `127.0.0.1:8000`). Does not touch USB or restart `y700`.

```bash
docker compose -f bridge/docker-compose.yml up -d --build
```

Default listen port: **8005**. Client default host: `192.168.1.100:8005` (override in `/3ds/android-3ds-stream/config.ini` on the SD card).

See [bridge/README.md](bridge/README.md).

## 3DS build

Requires [devkitPro](https://devkitpro.org/) (`devkitARM`, `3ds-dev`, `3ds-curl`, `3ds-mbedtls`, `bannertool`, `makerom`).

```bash
cd 3ds
python3 assets/generate_assets.py
make -j$(nproc)
# → android-3ds-stream.cia  (and .3dsx)
```

Or rely on GitHub Actions (`devkitpro/devkitarm:latest`) on push / `v*` tags.

## Tests

```bash
pip install -r bridge/requirements.txt
PYTHONPATH=shared/python:bridge/src pytest bridge/tests -q
```

## Bottom-screen controls

- **MODE** Fit / Fill / Wide (`800×240`)
- **SOUND** On/Off
- **TOUCHPAD** forward absolute touch to tablet
- **ABXY** Nintendo ↔ Xbox face-button swap
- **RECONNECT** / **UPDATE** / **EXIT**
