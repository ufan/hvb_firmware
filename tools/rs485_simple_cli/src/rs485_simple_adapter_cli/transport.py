"""
Serial transport for the RS485-simple protocol: request/response over a
byte-stream serial port, with simple timeout-based retry. The board
silently drops malformed/errored frames rather than replying with an error,
so retrying on timeout is the client's job.
"""

from __future__ import annotations

from typing import Optional

import serial

from .protocol import FRAME_LEN, Response, parse_response


class Rs485SimpleTransportError(Exception):
    """Raised when no valid response is received after all retries."""


class Rs485SimpleTransport:
    def __init__(self, port: str, baudrate: int = 115200, timeout: float = 0.5,
                 retries: int = 3):
        self._retries = retries
        try:
            self._serial = serial.Serial(port, baudrate=baudrate, timeout=timeout)
        except serial.SerialException as exc:
            raise Rs485SimpleTransportError(f"could not open {port}: {exc}") from exc

    def close(self) -> None:
        self._serial.close()

    def __enter__(self) -> "Rs485SimpleTransport":
        return self

    def __exit__(self, *exc_info) -> None:
        self.close()

    def exchange(self, request: bytes, expected_reg: Optional[int] = None) -> Response:
        last_error: Optional[Exception] = None
        for _ in range(self._retries):
            try:
                self._serial.reset_input_buffer()
                self._serial.write(request)
                raw = self._serial.read(FRAME_LEN)
            except serial.SerialException as exc:
                # A genuine I/O error (e.g. the adapter was unplugged) won't
                # fix itself on retry - fail fast with a clear message
                # instead of burning through all retries first.
                raise Rs485SimpleTransportError(f"serial I/O error: {exc}") from exc
            if len(raw) != FRAME_LEN:
                last_error = Rs485SimpleTransportError(
                    f"no/short reply (got {len(raw)} bytes: {raw.hex(' ')})")
                continue
            try:
                return parse_response(raw, expected_reg=expected_reg)
            except Exception as exc:  # noqa: BLE001 - any parse failure just retries
                last_error = exc
                continue
        raise Rs485SimpleTransportError(
            f"no valid response after {self._retries} attempts") from last_error
