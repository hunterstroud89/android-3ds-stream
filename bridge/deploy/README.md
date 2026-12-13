# Deploying the bridge on the NUC (no Docker)

Docker's default profile on the Proxmox host denies socketpair(), which breaks
Python asyncio inside plain containers, so the bridge runs as a systemd service
using the host's Python 3 plus two vendored pieces:

- `/opt/a3ds-bridge/vendor` - the pure-python `websockets` wheel, unzipped
- `/opt/a3ds-bridge/bin/ffmpeg` - static ffmpeg (johnvansickle.com) with libx264

Layout (mirrors the repo so `main.py` finds `shared/python`):

```
/opt/a3ds-bridge/bridge/src/a3ds_bridge/...
/opt/a3ds-bridge/shared/python/a3ds_protocol/...
/opt/a3ds-bridge/vendor/websockets/...
/opt/a3ds-bridge/bin/ffmpeg
/etc/systemd/system/a3ds-bridge.service   (this directory)
```

It listens on the LAN address only (192.168.1.100:8005) and connects to the
existing y700 ws-scrcpy server on 127.0.0.1:8000 exactly like the web gateway
does (proxy-adb to the tablet's tcp:8886, same video settings, so the shared
tablet encoder is not restarted).

## Tablet H.264 quirks the bridge handles

- The tablet encoder emits SPS/PPS **once, when it (re)starts**, never in band, and
  a late joiner only sees P frames and an IDR every ~4 s.  The bridge caches the
  SPS/PPS in `/var/lib/a3ds-bridge/h264-config.bin`, drops P frames until the
  first IDR and prepends the cached config before every IDR.  If no cache exists
  it makes the encoder re-emit one with a one-off SETUP that differs by -100 kbps
  followed by the normal SETUP (a ~1 s hiccup for other viewers).
- ffmpeg must NOT use `-fflags nobuffer` on the pipe (drops the first GOP), and
  x264 runs with a single slice so each 3DS VIDEO packet is one frame.
