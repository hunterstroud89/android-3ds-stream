"""Shared Android 3DS Stream protocol helpers (host-side)."""

from .framing import (
    MAGIC,
    HEADER_SIZE,
    MAX_PAYLOAD,
    PacketType,
    pack_header,
    unpack_header,
    pack_frame,
    unpack_frame,
)
from .uhid import (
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
)
from .semver import semver_cmp, is_newer

__all__ = [
    "MAGIC",
    "HEADER_SIZE",
    "MAX_PAYLOAD",
    "PacketType",
    "pack_header",
    "unpack_header",
    "pack_frame",
    "unpack_frame",
    "UHID_CREATE",
    "UHID_INPUT",
    "UHID_DESTROY",
    "HID_REPORT_SIZE",
    "GAMEPAD_REPORT_DESC",
    "encode_hid_report",
    "serialize_uhid_create",
    "serialize_uhid_input",
    "serialize_uhid_destroy",
    "dpad_hat",
    "semver_cmp",
    "is_newer",
]
