from a3ds_bridge.config import BridgeConfig
from a3ds_bridge.transcoder import build_ffmpeg_cmd, build_vf


def test_all_modes_are_800x240_lanczos_cas():
    cfg = BridgeConfig()
    for mode in (0, 1, 2):
        vf = build_vf(cfg, 800, 240, mode, 1280, 800)
        assert "flags=lanczos" in vf and "cas=0.3" in vf and vf.endswith("format=yuv420p")


def test_fit_keeps_tablet_aspect_on_half_width_pixels():
    cfg = BridgeConfig()
    assert "scale=766:240" in build_vf(cfg, 800, 240, 0, 1280, 802)
    assert "pad=800:240" in build_vf(cfg, 800, 240, 0, 1280, 802)
    assert "scale=800:250" in build_vf(cfg, 800, 240, 1, 1280, 800)


def test_pacing_drops_bursts_no_cfr_duplicates():
    cfg = BridgeConfig()
    cmd = build_ffmpeg_cmd(cfg, 800, 240, 0)
    vf = cmd[cmd.index("-vf") + 1]
    assert "RTCTIME" in vf and "prev_selected_t" in vf and "setpts=N" in vf
    assert cmd[cmd.index("-fps_mode") + 1] == "passthrough"
    assert "cfr" not in cmd
    assert cmd[cmd.index("-g") + 1] == "90"
