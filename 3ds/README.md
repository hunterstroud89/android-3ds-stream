# 3DS client (`NUC Stream`)

New 3DS XL homebrew built as **`android-3ds-stream.cia`** (plus `.3dsx`).

Version **v0.1.1** fixes a Home Menu `loader` crash (`R0=0xE0C046F8`) caused by a
malformed ExHeader in the v0.1.0 RSF (`JumpId`, SVC table, New3DS mode, Dependencies).
The RSF now follows the known-good Moonlight-N3DS template; MVD init is deferred until
the first video NAL so boot cannot die in `mvdstdInit`.

## Features

- **mvd:STD** hardware H.264 decode (Annex-B) → top screen Fit / Fill / Wide
- **ndsp** stereo s16le @ 32728 Hz
- Full input: Circle Pad, C-Stick, D-Pad, A/B/X/Y, L/R/ZL/ZR, Start/Select, optional touchpad
- Bottom UI (320×240) dark homelab aesthetic
- **Launch-time + manual** GitHub Releases updater via **libcurl + mbedTLS** (not `httpc`)
- Installs updates with `AM_StartCiaInstall` / `AM_FinishCiaInstall`

## Config (`/3ds/android-3ds-stream/config.ini`)

```ini
host=192.168.1.100
port=8005
mode=0
sound=1
touchpad=0
abxy_xbox=0
```

## Build

```bash
python3 assets/generate_assets.py
make -j$(nproc)
```

Artifacts: `android-3ds-stream.cia`, `android-3ds-stream.3dsx`.
