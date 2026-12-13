"""scrcpy-compatible UHID gamepad HID report + control message serialization."""

from __future__ import annotations

import struct

# scrcpy control message types
UHID_CREATE = 12
UHID_INPUT = 13
UHID_DESTROY = 14

HID_REPORT_SIZE = 15
HID_ID_GAMEPAD_FIRST = 3  # scrcpy SC_HID_ID_GAMEPAD_FIRST
VENDOR_ID = 0x045E
PRODUCT_ID = 0x028E
DEVICE_NAME = "Microsoft X-Box 360 Pad"

# Button bits in the 16-bit button field (LSB)
BTN_SOUTH = 0x0001
BTN_EAST = 0x0002
BTN_WEST = 0x0008
BTN_NORTH = 0x0010
BTN_L1 = 0x0040
BTN_R1 = 0x0080
BTN_BACK = 0x0400
BTN_START = 0x0800
BTN_GUIDE = 0x1000
BTN_L3 = 0x2000
BTN_R3 = 0x4000

# D-pad bits stored separately for hat encoding
DPAD_UP = 0x10000
DPAD_DOWN = 0x20000
DPAD_LEFT = 0x40000
DPAD_RIGHT = 0x80000

# Matching scrcpy hid_gamepad.c report descriptor (Z/Rz triggers, Rx/Ry right stick)
GAMEPAD_REPORT_DESC = bytes(
    [
        0x05, 0x01,
        0x09, 0x05,
        0xA1, 0x01,
        0xA1, 0x00,
        0x05, 0x01,
        0x09, 0x30,
        0x09, 0x31,
        0x09, 0x33,
        0x09, 0x34,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0x00, 0x00,
        0x75, 0x10,
        0x95, 0x04,
        0x81, 0x02,
        0x05, 0x01,
        0x09, 0x32,
        0x09, 0x35,
        0x15, 0x00,
        0x26, 0xFF, 0x7F,
        0x75, 0x10,
        0x95, 0x02,
        0x81, 0x02,
        0x05, 0x09,
        0x19, 0x01,
        0x29, 0x10,
        0x15, 0x00,
        0x25, 0x01,
        0x95, 0x10,
        0x75, 0x01,
        0x81, 0x02,
        0x05, 0x01,
        0x09, 0x39,
        0x15, 0x01,
        0x25, 0x08,
        0x75, 0x04,
        0x95, 0x01,
        0x81, 0x42,
        0xC0,
        0xC0,
    ]
)


def dpad_hat(buttons: int) -> int:
    """Encode D-pad bits into hat switch value 0..8 (scrcpy layout)."""
    up = bool(buttons & DPAD_UP)
    down = bool(buttons & DPAD_DOWN)
    left = bool(buttons & DPAD_LEFT)
    right = bool(buttons & DPAD_RIGHT)
    if up and left:
        return 8
    if up and right:
        return 2
    if up:
        return 1
    if down and left:
        return 6
    if down and right:
        return 4
    if down:
        return 5
    if left:
        return 7
    if right:
        return 3
    return 0


def encode_hid_report(
    *,
    left_x: int = 0x8000,
    left_y: int = 0x8000,
    right_x: int = 0x8000,
    right_y: int = 0x8000,
    l2: int = 0,
    r2: int = 0,
    buttons: int = 0,
) -> bytes:
    """Build a 15-byte HID input report (little-endian fields)."""
    left_x = max(0, min(0xFFFF, int(left_x)))
    left_y = max(0, min(0xFFFF, int(left_y)))
    right_x = max(0, min(0xFFFF, int(right_x)))
    right_y = max(0, min(0xFFFF, int(right_y)))
    l2 = max(0, min(0x7FFF, int(l2)))
    r2 = max(0, min(0x7FFF, int(r2)))
    btn16 = int(buttons) & 0xFFFF
    hat = dpad_hat(int(buttons)) & 0xFF
    return struct.pack(
        "<6HHB",
        left_x,
        left_y,
        right_x,
        right_y,
        l2,
        r2,
        btn16,
        hat,
    )


def _write16be(v: int) -> bytes:
    return struct.pack(">H", v & 0xFFFF)


def serialize_uhid_create(
    hid_id: int = HID_ID_GAMEPAD_FIRST,
    vendor_id: int = VENDOR_ID,
    product_id: int = PRODUCT_ID,
    name: str = DEVICE_NAME,
    report_desc: bytes = GAMEPAD_REPORT_DESC,
) -> bytes:
    name_b = name.encode("utf-8")[:127]
    out = bytearray()
    out.append(UHID_CREATE)
    out += _write16be(hid_id)
    out += _write16be(vendor_id)
    out += _write16be(product_id)
    out.append(len(name_b))
    out += name_b
    out += _write16be(len(report_desc))
    out += report_desc
    return bytes(out)


def serialize_uhid_input(hid_id: int, report: bytes) -> bytes:
    if len(report) > 0xFFFF:
        raise ValueError("HID report too large")
    return bytes([UHID_INPUT]) + _write16be(hid_id) + _write16be(len(report)) + report


def serialize_uhid_destroy(hid_id: int) -> bytes:
    return bytes([UHID_DESTROY]) + _write16be(hid_id)


def axis_from_circle(value: int, dead: int = 20, max_in: int = 156) -> int:
    """Map 3DS circle pad (-max_in..max_in) to HID axis 0..65535."""
    if abs(value) < dead:
        return 0x8000
    clamped = max(-max_in, min(max_in, value))
    norm = clamped / float(max_in)
    return max(0, min(0xFFFF, int(round((norm + 1.0) * 0.5 * 65535))))


def map_3ds_keys_to_buttons(
    keys: int,
    *,
    xbox_abxy: bool = False,
    key_a: int = 1 << 0,
    key_b: int = 1 << 1,
    key_select: int = 1 << 2,
    key_start: int = 1 << 3,
    key_right: int = 1 << 4,
    key_left: int = 1 << 5,
    key_up: int = 1 << 6,
    key_down: int = 1 << 7,
    key_r: int = 1 << 8,
    key_l: int = 1 << 9,
    key_x: int = 1 << 10,
    key_y: int = 1 << 11,
) -> int:
    """Map libctru KEY_* bits into scrcpy gamepad button bitfield (+ dpad high bits)."""
    buttons = 0
    if xbox_abxy:
        if keys & key_a:
            buttons |= BTN_SOUTH
        if keys & key_b:
            buttons |= BTN_EAST
        if keys & key_x:
            buttons |= BTN_WEST
        if keys & key_y:
            buttons |= BTN_NORTH
    else:
        if keys & key_a:
            buttons |= BTN_EAST
        if keys & key_b:
            buttons |= BTN_SOUTH
        if keys & key_x:
            buttons |= BTN_NORTH
        if keys & key_y:
            buttons |= BTN_WEST
    if keys & key_l:
        buttons |= BTN_L1
    if keys & key_r:
        buttons |= BTN_R1
    if keys & key_select:
        buttons |= BTN_BACK
    if keys & key_start:
        buttons |= BTN_START
    if keys & key_up:
        buttons |= DPAD_UP
    if keys & key_down:
        buttons |= DPAD_DOWN
    if keys & key_left:
        buttons |= DPAD_LEFT
    if keys & key_right:
        buttons |= DPAD_RIGHT
    return buttons
