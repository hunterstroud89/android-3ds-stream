#!/usr/bin/env python3
"""Entry point for the Android 3DS Stream NUC bridge."""

from __future__ import annotations

import argparse
import asyncio
import logging
import sys
from pathlib import Path

# Allow running without install
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "bridge" / "src"))
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_bridge.config import BridgeConfig
from a3ds_bridge.server import run_server


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Android 3DS Stream NUC bridge")
    parser.add_argument("--host", default=None, help="Listen host (default 0.0.0.0)")
    parser.add_argument("--port", type=int, default=None, help="Listen port (default 8005)")
    parser.add_argument("--y700-ws", default=None, help="ws-scrcpy WebSocket URL")
    parser.add_argument("--serial", default=None, help="Optional Android serial/udid")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args(argv)

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)s %(name)s: %(message)s",
    )

    cfg = BridgeConfig.from_env()
    if args.host:
        cfg.listen_host = args.host
    if args.port:
        cfg.listen_port = args.port
    if args.y700_ws:
        cfg.y700_ws = args.y700_ws
    if args.serial:
        cfg.y700_serial = args.serial

    try:
        asyncio.run(run_server(cfg))
    except KeyboardInterrupt:
        return 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
