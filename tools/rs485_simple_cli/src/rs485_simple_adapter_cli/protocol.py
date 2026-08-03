"""
Pure protocol logic for the jw_hvb RS485-simple adapter — fixed 4-byte
frames, no checksum, little-endian whole-volt values. No serial I/O here;
see transport.py for that.

Request  (host -> board): [SOF=0xAA][REG][VAL_LO][VAL_HI]
Response (board -> host): [SOF=0x55][REG][VAL_LO][VAL_HI]

REG: 0 = CH0 target voltage (write), 1 = CH0 measured voltage (read)
     2 = CH1 target voltage (write), 3 = CH1 measured voltage (read)
     4 = persist CH0 target voltage to NVS, 5 = persist CH1 target voltage
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Optional

FRAME_LEN = 4
SOF_REQUEST = 0xAA
SOF_RESPONSE = 0x55

CHANNEL_COUNT = 2


class ProtocolError(Exception):
    """Raised when a response frame is malformed or doesn't match the request."""


def _validate_channel(channel: int) -> None:
    if channel not in range(CHANNEL_COUNT):
        raise ValueError(f"channel must be 0..{CHANNEL_COUNT - 1}, got {channel}")


def target_reg(channel: int) -> int:
    """REG selector for channel's target-voltage (write) register."""
    _validate_channel(channel)
    return channel * 2


def measured_reg(channel: int) -> int:
    """REG selector for channel's measured-voltage (read) register."""
    _validate_channel(channel)
    return channel * 2 + 1


def persist_reg(channel: int) -> int:
    """REG selector for channel's 'persist target voltage to NVS' command."""
    _validate_channel(channel)
    return channel + 4


def build_request(reg: int, volts: int = 0) -> bytes:
    """Build a request frame. volts is ignored by the board for read regs."""
    if not (-32768 <= volts <= 32767):
        raise ValueError(f"volts out of int16 range: {volts}")
    return bytes([SOF_REQUEST, reg]) + struct.pack("<h", volts)


@dataclass(frozen=True)
class Response:
    reg: int
    volts: int


def parse_response(frame: bytes, expected_reg: Optional[int] = None) -> Response:
    if len(frame) != FRAME_LEN:
        raise ProtocolError(
            f"expected {FRAME_LEN}-byte frame, got {len(frame)}: {frame.hex(' ')}")
    if frame[0] != SOF_RESPONSE:
        raise ProtocolError(f"bad response SOF: 0x{frame[0]:02x} (frame {frame.hex(' ')})")
    reg = frame[1]
    if expected_reg is not None and reg != expected_reg:
        raise ProtocolError(f"reg mismatch: expected {expected_reg}, got {reg}")
    volts = struct.unpack("<h", frame[2:4])[0]
    return Response(reg=reg, volts=volts)
