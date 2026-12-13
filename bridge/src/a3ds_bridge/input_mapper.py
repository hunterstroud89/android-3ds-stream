"""Map A3DS input packets to scrcpy UHID gamepad reports."""

from __future__ import annotations

import struct
import sys
from pathlib import Path
from typing import Optional, Tuple

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_protocol.uhid import (  # noqa: E402
    HID_ID_GAMEPAD_FIRST,
    encode_hid_report,
    map_3ds_keys_to_buttons,
    axis_from_circle,
    serialize_uhid_create,
    serialize_uhid_input,
    serialize_uhid_destroy,
)

# libctru KEY_ZL / KEY_ZR
KEY_ZL = 1 << 14
KEY_ZR = 1 << 15

INPUT_STRUCT = struct.Struct("<IhhhhHHBBBBI Q".replace(" ", ""))


def parse_input_packet(payload: bytes) -> dict:
    if len(payload) < 32:
        raise ValueError("input packet too short")
    (
        keys,
        circle_x,
        circle_y,
        cstick_x,
        cstick_y,
        touch_x,
        touch_y,
        touch_active,
        abxy_xbox,
        touchpad,
        _r0,
        seq,
        _r1,
    ) = INPUT_STRUCT.unpack_from(payload)
    return {
        "keys": keys,
        "circle_x": circle_x,
        "circle_y": circle_y,
        "cstick_x": cstick_x,
        "cstick_y": cstick_y,
        "touch_x": touch_x,
        "touch_y": touch_y,
        "touch_active": touch_active,
        "abxy_xbox": bool(abxy_xbox),
        "touchpad": bool(touchpad),
        "seq": seq,
    }


class GamepadSession:
    def __init__(self, hid_id: int = 4) -> None:
        self.hid_id = hid_id
        self.created = False

    def create_msg(self) -> bytes:
        self.created = True
        return serialize_uhid_create(hid_id=self.hid_id)

    def destroy_msg(self) -> bytes:
        self.created = False
        return serialize_uhid_destroy(self.hid_id)

    def input_from_packet(self, payload: bytes) -> bytes:
        pkt = parse_input_packet(payload)
        buttons = map_3ds_keys_to_buttons(pkt["keys"], xbox_abxy=pkt["abxy_xbox"])
        l2 = 0x7FFF if (pkt["keys"] & KEY_ZL) else 0
        r2 = 0x7FFF if (pkt["keys"] & KEY_ZR) else 0
        # 3DS circle Y+: up; HID Y+: down — invert Y
        left_x = axis_from_circle(pkt["circle_x"])
        left_y = axis_from_circle(-pkt["circle_y"])
        right_x = axis_from_circle(pkt["cstick_x"], max_in=146)
        right_y = axis_from_circle(-pkt["cstick_y"], max_in=146)
        report = encode_hid_report(
            left_x=left_x,
            left_y=left_y,
            right_x=right_x,
            right_y=right_y,
            l2=l2,
            r2=r2,
            buttons=buttons,
        )
        return serialize_uhid_input(self.hid_id, report)


def touch_to_inject_msg(
    action: int,
    x: int,
    y: int,
    screen_w: int,
    screen_h: int,
    pressure: int = 1024,
    pointer_id: int = 7,
) -> bytes:
    """ws-scrcpy TouchControlMessage (type 2), 29 bytes, big-endian.

    action is an Android MotionEvent action: 0 DOWN, 1 UP, 2 MOVE.
    pressure is 0..1024 (scaled to the 0..0xFFFF the server expects).
    Layout: type u8, action u8, pointerId u64, x u32, y u32, screenW u16,
    screenH u16, pressure u16, buttons u32 (+1 pad byte, as the web client sends).
    """
    p = max(0, min(0xFFFF, int(pressure * 0xFFFF / 1024)))
    if action == 1:
        p = 0
    x = max(0, min(screen_w - 1, int(x)))
    y = max(0, min(screen_h - 1, int(y)))
    return struct.pack(">BBQIIHHHI", 2, action, pointer_id, x, y, screen_w, screen_h, p, 0) + b"\x00"
