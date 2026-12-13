import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_protocol.uhid import (  # noqa: E402
    UHID_CREATE,
    UHID_INPUT,
    UHID_DESTROY,
    HID_REPORT_SIZE,
    GAMEPAD_REPORT_DESC,
    encode_hid_report,
    serialize_uhid_create,
    serialize_uhid_input,
    serialize_uhid_destroy,
    dpad_hat,
    DPAD_UP,
    DPAD_RIGHT,
    BTN_SOUTH,
    BTN_EAST,
    map_3ds_keys_to_buttons,
)


def test_hid_report_size_and_neutral_sticks():
    report = encode_hid_report()
    assert len(report) == HID_REPORT_SIZE
    assert report[0:2] == b"\x00\x80"  # left_x = 0x8000 LE
    assert report[2:4] == b"\x00\x80"
    assert report[14] == 0  # hat centered


def test_dpad_hat_diagonals():
    assert dpad_hat(DPAD_UP) == 1
    assert dpad_hat(DPAD_UP | DPAD_RIGHT) == 2
    assert dpad_hat(0) == 0


def test_uhid_create_matches_scrcpy_layout():
    desc = bytes(range(1, 12))
    msg = serialize_uhid_create(
        hid_id=42,
        vendor_id=0x1234,
        product_id=0x5678,
        name="ABC",
        report_desc=desc,
    )
    expected = bytes(
        [
            UHID_CREATE,
            0,
            42,
            0x12,
            0x34,
            0x56,
            0x78,
            3,
            65,
            66,
            67,
            0,
            11,
            *desc,
        ]
    )
    assert msg == expected


def test_uhid_input_and_destroy():
    report = encode_hid_report(buttons=BTN_SOUTH | BTN_EAST)
    msg = serialize_uhid_input(42, report)
    assert msg[0] == UHID_INPUT
    assert msg[1:3] == b"\x00\x2a"
    assert msg[3:5] == b"\x00\x0f"
    assert msg[5:] == report
    destroy = serialize_uhid_destroy(42)
    assert destroy == bytes([UHID_DESTROY, 0, 42])


def test_report_desc_present():
    assert len(GAMEPAD_REPORT_DESC) > 40
    assert GAMEPAD_REPORT_DESC[0:2] == b"\x05\x01"


def test_nintendo_abxy_mapping():
    # KEY_A = bit0, KEY_B = bit1
    buttons = map_3ds_keys_to_buttons(1 << 0, xbox_abxy=False)
    assert buttons & BTN_EAST
    assert not (buttons & BTN_SOUTH)
    buttons_x = map_3ds_keys_to_buttons(1 << 0, xbox_abxy=True)
    assert buttons_x & BTN_SOUTH
