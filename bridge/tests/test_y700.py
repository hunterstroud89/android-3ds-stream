import sys
sys.path.insert(0, "bridge/src")
sys.path.insert(0, "shared/python")

from a3ds_bridge.y700_client import build_setup_message, build_ws_url, parse_sps_size, wake_messages
from a3ds_bridge.input_mapper import touch_to_inject_msg
from a3ds_bridge.transcoder import Transcoder, build_ffmpeg_cmd
from a3ds_bridge.config import BridgeConfig


def test_setup_message_matches_gateway():
    m = build_setup_message()
    assert len(m) == 36 and m[0] == 101
    # bitrate 5.5M, fps 60, iframe 2, bounds 1280x1280 (same bytes the gateway forces)
    assert m[1:14] == bytes([0, 0x53, 0xEC, 0x60, 0, 0, 0, 60, 2, 5, 0, 5, 0])


def test_ws_url_proxy_adb():
    u = build_ws_url("ws://127.0.0.1:8000", "HA29DDZL")
    assert u == "ws://127.0.0.1:8000/?action=proxy-adb&remote=tcp%3A8886&udid=HA29DDZL"


def test_wake_messages():
    a, b = wake_messages()
    assert len(a) == 14 and a[0] == 0 and a[1] == 0 and b[1] == 1


def test_touch_message_layout():
    m = touch_to_inject_msg(0, 640, 400, 1280, 800)
    assert len(m) == 29 and m[0] == 2 and m[1] == 0
    assert int.from_bytes(m[10:14], "big") == 640 and int.from_bytes(m[14:18], "big") == 400
    assert int.from_bytes(m[18:20], "big") == 1280 and int.from_bytes(m[20:22], "big") == 800
    up = touch_to_inject_msg(1, 0, 0, 1280, 800)
    assert int.from_bytes(up[22:24], "big") == 0


def test_sps_size_640x480_like():
    # baseline SPS for 640x480 (profile 66, level 3.0)
    sps = bytes.fromhex("0000000167 42c01e 95a0 280f 68".replace(" ", ""))
    # Not guaranteed valid; parser must not raise
    parse_sps_size(sps)


def test_nal_split():
    buf = bytearray(b"\x00\x00\x00\x01\x67aa\x00\x00\x00\x01\x68bb\x00\x00\x01\x65cc")
    i = Transcoder._find_start(buf, 4)
    assert i == 7 and bytes(buf[:i]) == b"\x00\x00\x00\x01\x67aa"


def test_ffmpeg_cmd_modes():
    cfg = BridgeConfig()
    # v0.1.9: every mode is 800x240 (Lanczos + CAS)
    assert "pad=800:240" in " ".join(build_ffmpeg_cmd(cfg, 800, 240, 0))
    assert "crop=800:240" in " ".join(build_ffmpeg_cmd(cfg, 800, 240, 1))
    assert "scale=800:240:flags=lanczos," in " ".join(build_ffmpeg_cmd(cfg, 800, 240, 2))


def test_parse_sps_size_real_tablet_config():
    # SPS+PPS emitted by the Y700's c2.qti.avc.encoder (High 4.0)
    cfg = bytes.fromhex("0000000167640028acb4028032d3505060506d0a13500000000168ee06f2c0")
    dims = parse_sps_size(cfg)
    assert dims is not None and dims[0] > 0 and dims[1] > 0, dims
    print("sps dims", dims)


def test_ffmpeg_rate_control_compact_keyframes():
    cfg = BridgeConfig()
    cmd = build_ffmpeg_cmd(cfg, 800, 240, 0)
    assert cmd[cmd.index("-g") + 1] == "90"          # 3 s GOP at 30 fps
    assert cmd[cmd.index("-bufsize") + 1] == "300k"  # 0.25 s VBV -> compact IDRs
    assert cmd[cmd.index("-maxrate") + 1] == cfg.bitrate == "1200k"
