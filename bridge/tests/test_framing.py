import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_protocol.framing import (  # noqa: E402
    MAGIC,
    HEADER_SIZE,
    PacketType,
    pack_header,
    unpack_header,
    pack_frame,
    unpack_frame,
    FrameReader,
)


def test_pack_unpack_header_roundtrip():
    raw = pack_header(PacketType.VIDEO, flags=0x11, length=42)
    assert len(raw) == HEADER_SIZE
    assert raw[:4] == b"A3DS" or int.from_bytes(raw[:4], "little") == MAGIC
    ptype, flags, length = unpack_header(raw)
    assert ptype == PacketType.VIDEO
    assert flags == 0x11
    assert length == 42


def test_pack_frame_with_payload():
    payload = b"\x00\x00\x00\x01\x67"
    frame = pack_frame(PacketType.VIDEO, payload)
    ptype, flags, body = unpack_frame(frame)
    assert ptype == PacketType.VIDEO
    assert flags == 0
    assert body == payload


def test_frame_reader_reassembles_split_tcp():
    frame = pack_frame(PacketType.AUDIO, b"\x01\x02\x03\x04")
    reader = FrameReader()
    mid = len(frame) // 2
    reader.feed(frame[:mid])
    assert reader.next_frame() is None
    reader.feed(frame[mid:])
    got = reader.next_frame()
    assert got is not None
    ptype, _flags, body = got
    assert ptype == PacketType.AUDIO
    assert body == b"\x01\x02\x03\x04"


def test_bad_magic_rejected():
    bad = bytearray(pack_header(PacketType.HELLO, length=0))
    bad[0] = 0x00
    try:
        unpack_header(bytes(bad))
        assert False, "expected ValueError"
    except ValueError as e:
        assert "magic" in str(e).lower()
