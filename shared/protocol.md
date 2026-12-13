# Android 3DS Stream Wire Protocol (v1)

Framed TCP packets between the New 3DS XL client and the NUC bridge (default port `8005`).

## Frame header (little-endian, 12 bytes)

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | Magic `A3DS` (`0x53443341`) |
| 4 | 2 | Type (`PacketType`) |
| 6 | 2 | Flags |
| 8 | 4 | Payload length in bytes |

Payload follows immediately. Max payload: `1_048_576` bytes.

## Packet types

| Value | Name | Direction | Payload |
|-------|------|-----------|---------|
| 1 | `VIDEO` | Bridge → 3DS | Annex-B H.264 NAL unit(s), may include start codes |
| 2 | `AUDIO` | Bridge → 3DS | Interleaved stereo s16le PCM @ 32728 Hz |
| 3 | `INPUT` | 3DS → Bridge | `InputPacket` (32 bytes) |
| 4 | `TOUCH` | 3DS → Bridge | `TouchPacket` (16 bytes) |
| 5 | `CONTROL` | Bidirectional | `ControlPacket` |
| 6 | `TELEMETRY` | Bridge → 3DS | `TelemetryPacket` |
| 7 | `HELLO` | Bidirectional | UTF-8 capability string |
| 8 | `LOG` | 3DS → Bridge | UTF-8 debug line, logged as `[3DS] ...` |

## InputPacket (32 bytes, little-endian)

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `keys` bitmask (`KEY_*` from libctru) |
| 4 | 2 | Circle Pad X (−156…156) |
| 6 | 2 | Circle Pad Y (−156…156) |
| 8 | 2 | C-Stick X (−146…146) |
| 10 | 2 | C-Stick Y (−146…146) |
| 12 | 2 | Touch X (0…319) |
| 14 | 2 | Touch Y (0…239) |
| 16 | 1 | Touch active (0/1) |
| 17 | 1 | ABXY map mode (`0`=Nintendo, `1`=Xbox) |
| 18 | 1 | Touchpad mode (0/1) |
| 19 | 1 | Reserved |
| 20 | 4 | Sequence |
| 24 | 8 | Reserved / padding |

## TouchPacket (16 bytes)

Absolute tablet touch when touchpad mode is enabled.

| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | Action (`0` up, `1` down, `2` move) |
| 1 | 1 | Reserved |
| 2 | 2 | X in tablet space (0…`screen_w`-1) |
| 4 | 2 | Y in tablet space (0…`screen_h`-1) |
| 6 | 2 | Pressure (0…1024) |
| 8 | 2 | Screen width |
| 10 | 2 | Screen height |
| 12 | 4 | Reserved |

## ControlPacket

| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | Opcode |
| 1 | 1 | Arg0 |
| 2 | 2 | Arg1 |
| 4 | 4 | Arg2 |

Opcodes: `0`=set video mode (0 Fit / 1 Fill / 2 Wide), `1`=mute, `2`=request telemetry, `3`=set bitrate kbps.

## TelemetryPacket

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | FPS × 100 |
| 4 | 4 | Bitrate bits/s |
| 8 | 4 | Audio sample rate |
| 12 | 2 | Video width |
| 14 | 2 | Video height |
| 16 | 1 | Connected (0/1) |
| 17 | 1 | Audio active (0/1) |
| 18 | 14 | Reserved |
