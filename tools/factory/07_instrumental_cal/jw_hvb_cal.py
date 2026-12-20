#!/usr/bin/env python3
"""
jw_hvb Official Instrumental Calibration (HDM3065-2000V-50A + Unloaded 2-Step).

Copyright (c) 2026 Jianwei
SPDX-License-Identifier: Apache-2.0

*** THIS COMMANDS REAL HIGH VOLTAGE (up to ~90% of the board's rated max,
~1800 V at default settings) ON THE CHANNEL'S HV OUTPUT TERMINALS. ***

Why 2 steps (see docs/guide/calibration-theory.md §3):
  - HDM3065 >= 100 V ranges have a fixed 10 MOhm input impedance. Across
    jw_hvb's series R12-R15 (4 x 100 kOhm = 400 kOhm), that 10 MOhm load
    causes -3.85% (-77 V @ 2000 V) droop at TP4 while the DMM is attached.
  - Step 1 (meas-v): Connect HDM3065 HI -> TP4 (Vout+), LO -> GND1 (active
    channel's isolated GND1, NEVER TP6 and NEVER digital GND). Both the DMM
    and the board's 400 MOhm divider tap TP4 directly, so droop cancels 100%.
    Fit and commit v_cal_{k, k_exp, b}.
  - Interactive Disconnect Barrier: Disconnect the 10 MOhm DMM (and any
    1 GOhm / 2 GOhm load resistor) so TP4 is completely unloaded.
  - Step 2 (out + unloaded i_cal_b): Sweep DAC codes unloaded, compute true
    unloaded voltage from the newly DMM-calibrated v_cal_*, fit out_cal_*,
    derive unloaded i_cal_b (leaving factory 0.1% shunt i_cal_k = 14901e-6
    untouched), and commit.
  - Optional Step 3 (--verify-current): Normal-mode current linearity check
    against a known HV load resistor (e.g. RI80 1 GOhm / 2 GOhm +/-5%).

Source of truth for register addresses: docs/guide/modbus-reference.md.
"""

import argparse
import ctypes
import datetime
import json
import math
import os
import pathlib
import select
import signal
import socket
import statistics
import sys
import time
from urllib.parse import parse_qs, urlparse

try:
    import serial
except ImportError:  # pragma: no cover - optional for serial:// DMM transport
    serial = None

try:
    import minimalmodbus
except ImportError:  # pragma: no cover - allows unit tests without serial deps
    minimalmodbus = None

# ---------------------------------------------------------------------------
# Register map (absolute Modbus addresses, 0-based, Protocol v4.0).
# ---------------------------------------------------------------------------
SYS_PROTO_MAJOR = 0
SYS_PROTO_MINOR = 1
SYS_VARIANT_ID = 2
SYS_SUPPORTED_CH = 4
SYS_FW_VERSION_HI = 10
SYS_ACTIVE_MODE = 12
SYS_CURRENT_UNIT_EXP = 15
SYS_BOARD_HW_REV = 16
SYS_VOLTAGE_UNIT_EXP = 21
SYS_OPERATING_MODE = 0  # holding

CH_BASE = lambda c: 40 + c * 64
CH_STATUS = lambda c: CH_BASE(c) + 0                 # input
CH_CAPABILITIES = lambda c: CH_BASE(c) + 10          # input
CH_MEASURED_VOLTAGE_HI = lambda c: CH_BASE(c) + 12   # input, INT32 (10^v_exp V/LSB, default -3 = 1 mV)
CH_RAW_ADC_VOLTAGE_HI = lambda c: CH_BASE(c) + 14    # input, INT32 (hi,lo)
CH_MEASURED_CURRENT_HI = lambda c: CH_BASE(c) + 16   # input, INT32 (10^i_exp A/LSB, default -12 = 1 pA)
CH_RAW_ADC_CURRENT_HI = lambda c: CH_BASE(c) + 18    # input, INT32 (hi,lo)

CH_OUTPUT_ACTION_CMD = lambda c: CH_BASE(c) + 0      # holding (1=Enable, 2=Disable Graceful)
CH_CFG_TARGET_VOLTAGE_HI = lambda c: CH_BASE(c) + 4  # holding, INT32 (hi,lo)

OUTPUT_ACTION_ENABLE = 1
OUTPUT_ACTION_DISABLE_GRACEFUL = 2

CH_OUTPUT_CAL_K_HI = lambda c: CH_BASE(c) + 30       # holding, UINT32
CH_OUTPUT_CAL_B_HI = lambda c: CH_BASE(c) + 32       # holding, INT32
CH_OUTPUT_CAL_K_EXP = lambda c: CH_BASE(c) + 34      # holding, INT16 [-12, 4]
CH_MEASURED_V_CAL_K_HI = lambda c: CH_BASE(c) + 36   # holding, UINT32
CH_MEASURED_V_CAL_B_HI = lambda c: CH_BASE(c) + 38   # holding, INT32
CH_MEASURED_V_CAL_K_EXP = lambda c: CH_BASE(c) + 40  # holding, INT16 [-12, 4]
CH_MEASURED_I_CAL_K_HI = lambda c: CH_BASE(c) + 42   # holding, UINT32
CH_MEASURED_I_CAL_B_HI = lambda c: CH_BASE(c) + 44   # holding, INT32
CH_MEASURED_I_CAL_K_EXP = lambda c: CH_BASE(c) + 46  # holding, INT16 [-12, 4]

CH_CAL_OUTPUT_ENABLE = lambda c: CH_BASE(c) + 50     # holding
CH_CAL_DAC_CODE = lambda c: CH_BASE(c) + 51          # holding
CH_CAL_SAMPLE_CMD = lambda c: CH_BASE(c) + 52        # holding
CH_CAL_COMMIT_CMD = lambda c: CH_BASE(c) + 53        # holding

EXT_CAL_UNLOCK = 1064
EXT_CAL_EXIT = 1065

JW_HVB_VARIANT_ID = 1

STATUS_OUTPUT_ENABLED = 0x0002
STATUS_RAMPING = 0x0004
STATUS_MEASUREMENT_STALE = 0x0040

CH_CAP_RAW_OUTPUT_DRIVE = 0x0002
CH_CAP_VOLTAGE_MEASUREMENT = 0x0004
CH_CAP_CURRENT_MEASUREMENT = 0x0008

CAL_UNLOCK_STEP1 = 0xCA1B
CAL_UNLOCK_STEP2 = 0xA11B
OPERATING_MODE_CALIBRATION = 2

JW_HVB_MAX_VOLTAGE_V = 2000.0
MIN_CAL_K_EXP = -12
MAX_CAL_K_EXP = 4
MAX_CAL_K_MANTISSA = 999_999_999

DEFAULT_FRACTIONS = [0.10, 0.30, 0.50, 0.70, 0.90]
DEFAULT_SAMPLES_PER_POINT = [5, 4, 3, 3, 2]
DEFAULT_LOAD_SUSPECT_FRACTION = 0.05
DEFAULT_MAX_RESIDUAL_V = 5.0
DEFAULT_DMM_NPLC = 10
DEFAULT_DMM_RANGE_V = 2000.0
DEFAULT_DMM_DISCONNECT_MAX_V = 5.0

RETRIES = 3
RETRY_BACKOFF_S = 0.3


# ---------------------------------------------------------------------------
# DMM Backend Abstraction
# ---------------------------------------------------------------------------
class DmmError(RuntimeError):
    """Raised when DMM communication, configuration, or reading fails."""


class DmmBackend:
    """Base interface for external voltage reference DMMs."""

    def idn(self) -> str:
        raise NotImplementedError

    def configure_dcv(self, range_v: float = DEFAULT_DMM_RANGE_V,
                      nplc: float = DEFAULT_DMM_NPLC) -> None:
        raise NotImplementedError

    def read_dcv(self, n_samples: int = 1, inter_sample_s: float = 0.0) -> list:
        raise NotImplementedError

    def close(self) -> None:
        pass


class _ScpiBaseDmm(DmmBackend):
    """Shared SCPI command sequence for HDM3065-2000V-50A (TCP / USB-TMC)."""

    def __init__(self, nplc: float = DEFAULT_DMM_NPLC):
        self._nplc = nplc
        self._idn_str = None

    def _write_line(self, cmd: str) -> None:
        raise NotImplementedError

    def _query_line(self, cmd: str) -> str:
        raise NotImplementedError

    def _check_err(self, context: str) -> None:
        err = self._query_line("SYST:ERR?")
        if not err.startswith("+0") and not err.startswith("0"):
            raise DmmError(f"DMM SCPI error after {context}: {err}")

    def idn(self) -> str:
        if self._idn_str is None:
            self._idn_str = self._query_line("*IDN?")
        return self._idn_str

    def configure_dcv(self, range_v: float = DEFAULT_DMM_RANGE_V,
                      nplc: float = DEFAULT_DMM_NPLC) -> None:
        self._nplc = nplc
        self._write_line("*CLS")
        self._write_line(f"CONF:VOLT:DC {range_v:g}")
        self._check_err(f"CONF:VOLT:DC {range_v:g}")
        self._write_line(f"VOLT:DC:NPLC {nplc:g}")
        self._check_err(f"VOLT:DC:NPLC {nplc:g}")

        # HDM3065_2000V_50A firmware quirk: CONF? reports +1.000000E+03 even
        # when the instrument is genuinely in 2000 V range. Always verify via
        # SENS:VOLT:DC:RANG? instead.
        actual_range = float(self._query_line("SENS:VOLT:DC:RANG?"))
        if actual_range < range_v * 0.99:
            raise DmmError(
                f"DMM failed to enter {range_v:g} V range "
                f"(SENS:VOLT:DC:RANG? returned {actual_range:g} V)"
            )

    def read_dcv(self, n_samples: int = 1, inter_sample_s: float = 0.0) -> list:
        readings = []
        for idx in range(n_samples):
            raw = self._query_line("READ?")
            try:
                val = float(raw)
            except ValueError as exc:
                raise DmmError(f"Unparseable DMM READ? response: {raw!r}") from exc
            if not math.isfinite(val) or abs(val) > 1e8:
                raise DmmError(f"DMM overload / non-finite reading: {raw!r}")
            readings.append(val)
            if idx < n_samples - 1 and inter_sample_s > 0:
                time.sleep(inter_sample_s)
        return readings


class ScpiTcpDmm(_ScpiBaseDmm):
    """SCPI raw TCP socket backend (default port 5025 for HDM3065)."""

    def __init__(self, host: str, port: int = 5025, timeout: float = 5.0,
                 nplc: float = DEFAULT_DMM_NPLC, sock=None):
        super().__init__(nplc=nplc)
        self.host = host
        self.port = port
        self.timeout = timeout
        self._sock = sock if sock is not None else socket.create_connection(
            (host, port), timeout=timeout
        )
        self._sock.settimeout(timeout)

    def _write_line(self, cmd: str) -> None:
        self._sock.sendall((cmd + "\n").encode("ascii"))
        time.sleep(0.05)

    def _query_line(self, cmd: str) -> str:
        self._sock.sendall((cmd + "\n").encode("ascii"))
        buf = bytearray()
        while not buf.endswith(b"\n"):
            chunk = self._sock.recv(1024)
            if not chunk:
                raise DmmError(f"DMM TCP connection closed while waiting for {cmd!r}")
            buf.extend(chunk)
        return buf.decode("ascii", errors="replace").strip()

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            finally:
                self._sock = None


def discover_linux_usbtmc(dev_dir: str = "/dev",
                          sys_usbmisc_dir: str = "/sys/class/usbmisc") -> list:
    """Discover /dev/usbtmc* character devices and read sysfs USB identity metadata."""
    dev_root = pathlib.Path(dev_dir)
    sys_root = pathlib.Path(sys_usbmisc_dir)
    if not dev_root.exists():
        return []

    def _read_txt(p: pathlib.Path) -> str:
        try:
            return p.read_text(encoding="utf-8", errors="ignore").strip()
        except OSError:
            return ""

    def _sort_key(p: pathlib.Path):
        suffix = p.name.replace("usbtmc", "")
        return (0, int(suffix)) if suffix.isdigit() else (1, p.name)

    found = []
    for dev_path in sorted(dev_root.glob("usbtmc*"), key=_sort_key):
        sys_iface = sys_root / dev_path.name / "device"
        usb_dev = sys_iface.resolve().parent if sys_iface.exists() else sys_iface
        vid = _read_txt(usb_dev / "idVendor") or _read_txt(sys_iface / "idVendor")
        pid = _read_txt(usb_dev / "idProduct") or _read_txt(sys_iface / "idProduct")
        mfg = _read_txt(usb_dev / "manufacturer") or _read_txt(sys_iface / "manufacturer")
        prod = _read_txt(usb_dev / "product") or _read_txt(sys_iface / "product")
        label = f"{mfg} {prod} {vid}:{pid}".lower()
        is_hantek = ("hantek" in label or "hdm30" in label
                     or (vid.lower() == "049f" and pid.lower() == "605e")
                     or vid.lower() == "2474")
        found.append({
            "path": str(dev_path),
            "vid": vid,
            "pid": pid,
            "manufacturer": mfg,
            "product": prod,
            "is_hantek": is_hantek,
        })
    found.sort(key=lambda item: (0 if item["is_hantek"] else 1, item["path"]))
    return found


class ScpiUsbtmcDmm(_ScpiBaseDmm):
    """Unbuffered Linux kernel /dev/usbtmc* backend (uses os.open/poll/os.read)."""

    def __init__(self, device_path: str, nplc: float = DEFAULT_DMM_NPLC,
                 timeout: float = 5.0, fd: int = None,
                 poll_factory=None, os_read=None, os_write=None, os_close=None):
        super().__init__(nplc=nplc)
        self.device_path = device_path
        self.timeout = timeout
        self._read = os_read or os.read
        self._write = os_write or os.write
        self._close = os_close or os.close
        self._poll_factory = poll_factory or getattr(select, "poll", None)
        if fd is not None:
            self._fd = fd
        else:
            try:
                self._fd = os.open(device_path, os.O_RDWR)
            except PermissionError as exc:
                raise DmmError(
                    f"Permission denied opening {device_path} — add udev rule "
                    f'(GROUP="plugdev", MODE="0666") and re-plug USB.'
                ) from exc

    def _write_all(self, data: bytes) -> None:
        sent = 0
        while sent < len(data):
            n = self._write(self._fd, data[sent:])
            if n <= 0:
                raise DmmError(f"Short write on {self.device_path}")
            sent += n

    def _write_line(self, cmd: str) -> None:
        self._write_all((cmd + "\n").encode("ascii"))
        time.sleep(0.05)

    def _query_line(self, cmd: str) -> str:
        self._write_all((cmd + "\n").encode("ascii"))
        deadline = time.monotonic() + self.timeout
        buf = bytearray()
        while b"\n" not in buf:
            rem_s = deadline - time.monotonic()
            if rem_s <= 0:
                raise DmmError(f"USBTMC timeout waiting for {cmd!r} on {self.device_path}")
            if self._poll_factory is not None:
                poller = self._poll_factory()
                poller.register(self._fd, getattr(select, "POLLIN", 1))
                events = poller.poll(max(1, int(rem_s * 1000)))
                if not events:
                    raise DmmError(f"USBTMC timeout waiting for {cmd!r} on {self.device_path}")
            chunk = self._read(self._fd, 4096)
            if not chunk:
                break
            buf.extend(chunk)
            if len(buf) > 65536:
                break
        line = bytes(buf).split(b"\n", 1)[0]
        reply = line.decode("ascii", errors="replace").strip()
        if not reply:
            raise DmmError(f"Empty USBTMC reply for {cmd!r} on {self.device_path}")
        return reply

    def close(self) -> None:
        if self._fd is not None:
            try:
                self._close(self._fd)
            finally:
                self._fd = None


def _load_visa_cdll():
    candidates = ["visa64.dll", "visa32.dll"] if sys.platform.startswith("win") else ["libvisa.so", "libvisa.so.0"]
    loader = getattr(ctypes, "WinDLL", ctypes.CDLL) if sys.platform.startswith("win") else ctypes.CDLL
    for name in candidates:
        try:
            lib = loader(name)
            return lib
        except OSError:
            continue
    return None


class ScpiVisaDllDmm(_ScpiBaseDmm):
    """Dynamic ctypes IVI-VISA USBTMC backend (visa64.dll / libvisa.so; zero pyvisa dependency)."""

    VI_ATTR_TMO_VALUE = 0x3FFF001A

    def __init__(self, resource_name: str = "auto", nplc: float = DEFAULT_DMM_NPLC,
                 timeout: float = 5.0, visa_lib=None):
        super().__init__(nplc=nplc)
        self.timeout = timeout
        self._lib = visa_lib if visa_lib is not None else _load_visa_cdll()
        if self._lib is None:
            raise DmmError("No IVI-VISA runtime library (visa64.dll / libvisa.so) found")
        self._rm = ctypes.c_uint32(0)
        self._instr = ctypes.c_uint32(0)

        if self._lib.viOpenDefaultRM(ctypes.byref(self._rm)) < 0 or self._rm.value == 0:
            raise DmmError("VISA viOpenDefaultRM failed")

        target = resource_name
        if not target or target.lower() == "auto":
            target = self._find_usb_resource()

        if self._lib.viOpen(self._rm, target.encode("ascii"), 0,
                            int(timeout * 1000), ctypes.byref(self._instr)) < 0 or self._instr.value == 0:
            self.close()
            raise DmmError(f"VISA viOpen failed for {target!r}")
        self.resource_name = target
        self._lib.viSetAttribute(self._instr, self.VI_ATTR_TMO_VALUE, ctypes.c_uint64(int(timeout * 1000)))

    def _find_usb_resource(self) -> str:
        fl = ctypes.c_uint32(0)
        cnt = ctypes.c_uint32(0)
        desc = ctypes.create_string_buffer(512)
        st = self._lib.viFindRsrc(self._rm, b"USB?*::INSTR", ctypes.byref(fl), ctypes.byref(cnt), desc)
        if st < 0 or cnt.value == 0:
            self.close()
            raise DmmError("No USB?*::INSTR resources reported by VISA")
        found = [desc.value.decode("ascii", errors="replace")]
        for _ in range(1, cnt.value):
            if self._lib.viFindNext(fl, desc) >= 0:
                found.append(desc.value.decode("ascii", errors="replace"))
        self._lib.viClose(fl)
        for r in found:
            low = r.lower()
            if "049f" in low or "2474" in low or "hantek" in low:
                return r
        return found[0]

    def _write_line(self, cmd: str) -> None:
        payload = (cmd + "\n").encode("ascii")
        written = ctypes.c_uint32(0)
        st = self._lib.viWrite(self._instr, payload, len(payload), ctypes.byref(written))
        if st < 0 or written.value != len(payload):
            raise DmmError(f"VISA viWrite failed (status={st}) for {cmd!r}")
        time.sleep(0.05)

    def _query_line(self, cmd: str) -> str:
        self._write_line(cmd)
        buf = ctypes.create_string_buffer(4096)
        ret = ctypes.c_uint32(0)
        st = self._lib.viRead(self._instr, buf, 4096, ctypes.byref(ret))
        if st < 0:
            raise DmmError(f"VISA viRead failed (status={st}) for {cmd!r}")
        return buf.raw[:ret.value].decode("ascii", errors="replace").strip()

    def close(self) -> None:
        if getattr(self, "_instr", None) and self._instr.value:
            try:
                self._lib.viClose(self._instr)
            finally:
                self._instr = ctypes.c_uint32(0)
        if getattr(self, "_rm", None) and self._rm.value:
            try:
                self._lib.viClose(self._rm)
            finally:
                self._rm = ctypes.c_uint32(0)


class ScpiSerialDmm(_ScpiBaseDmm):
    """RS-232 / USB-CDC serial SCPI backend (serial://<port>?baud=115200)."""

    def __init__(self, port: str, baud: int = 115200,
                 timeout: float = 5.0, nplc: float = DEFAULT_DMM_NPLC,
                 serial_conn=None):
        super().__init__(nplc=nplc)
        self.port = port
        self.baud = baud
        self.timeout = timeout
        if serial_conn is not None:
            self._ser = serial_conn
        else:
            if serial is None:
                raise DmmError("pyserial is required for serial:// DMM transport")
            self._ser = serial.Serial(port, baudrate=baud, timeout=timeout, write_timeout=timeout)

    def _write_line(self, cmd: str) -> None:
        self._ser.write((cmd + "\n").encode("ascii"))
        time.sleep(0.05)

    def _query_line(self, cmd: str) -> str:
        self._ser.write((cmd + "\n").encode("ascii"))
        line = self._ser.readline()
        reply = line.decode("ascii", errors="replace").strip()
        if not reply:
            raise DmmError(f"Serial SCPI timeout/empty reply for {cmd!r} on {self.port}")
        return reply

    def close(self) -> None:
        if self._ser is not None:
            try:
                self._ser.close()
            finally:
                self._ser = None


class ManualDmm(DmmBackend):
    """Operator-entered fallback when SCPI transport is unavailable."""

    def __init__(self, label: str = "Manual Operator Entry", input_fn=input):
        self._label = label
        self._input_fn = input_fn

    def idn(self) -> str:
        return self._label

    def configure_dcv(self, range_v: float = DEFAULT_DMM_RANGE_V,
                      nplc: float = DEFAULT_DMM_NPLC) -> None:
        print(f"  [Manual DMM] Set DMM to {range_v:g} V DC range, NPLC {nplc:g}.")

    def read_dcv(self, n_samples: int = 1, inter_sample_s: float = 0.0) -> list:
        while True:
            raw = self._input_fn("      Enter DMM voltage reading (V): ").strip()
            try:
                val = float(raw)
                if math.isfinite(val):
                    return [val]
            except ValueError:
                pass
            print(f"      Invalid number {raw!r}, please re-enter.")


def create_dmm(spec: str, nplc: float = DEFAULT_DMM_NPLC,
               timeout: float = 5.0) -> DmmBackend:
    """Create a DmmBackend from a URI spec:
      - scpi://192.168.101.9:5025 (or tcp://192.168.101.9[:5025])
      - usb / usbtmc://auto / usbtmc:///dev/usbtmc0 / usbtmc://USB0::...::INSTR
      - serial:///dev/ttyUSB1?baud=115200 / serial://COM4?baud=115200
      - manual
    """
    raw = spec.strip()
    low = raw.lower()
    if low == "manual":
        return ManualDmm()
    if low in ("usb", "usbtmc", "usbtmc://auto", "usbtmc://"):
        devs = discover_linux_usbtmc()
        if devs:
            return ScpiUsbtmcDmm(devs[0]["path"], nplc=nplc, timeout=timeout)
        if _load_visa_cdll() is not None:
            return ScpiVisaDllDmm("auto", nplc=nplc, timeout=timeout)
        raise DmmError(
            "No USBTMC DMM detected (/dev/usbtmc* absent and no visa64.dll/libvisa.so found). "
            "Connect HDM3065 USB Device port or pass --dmm scpi://<ip>:5025."
        )

    parsed = urlparse(raw)
    scheme = parsed.scheme.lower()
    if scheme in ("scpi", "tcp"):
        if not parsed.hostname:
            raise ValueError(f"Invalid SCPI TCP URI (missing host): {spec!r}")
        port = parsed.port or 5025
        return ScpiTcpDmm(parsed.hostname, port=port, timeout=timeout, nplc=nplc)
    if scheme == "usbtmc":
        target = parsed.netloc + parsed.path if parsed.netloc else parsed.path
        if "::INSTR" in target or target.upper().startswith("USB"):
            return ScpiVisaDllDmm(target, nplc=nplc, timeout=timeout)
        if not parsed.path:
            raise ValueError(f"Invalid USB-TMC URI (missing device path): {spec!r}")
        return ScpiUsbtmcDmm(parsed.path, nplc=nplc, timeout=timeout)
    if scheme == "serial":
        port_path = f"{parsed.netloc}{parsed.path}" if parsed.netloc else parsed.path
        baud = 115200
        if ":" in port_path and not port_path.upper().startswith("COM:"):
            # Handle serial:///dev/ttyUSB1:9600 or serial://COM4:9600
            head, tail = port_path.rsplit(":", 1)
            if tail.isdigit():
                port_path = head
                baud = int(tail)
        qs = parse_qs(parsed.query)
        if "baud" in qs and qs["baud"]:
            baud = int(qs["baud"][0])
        if not port_path:
            raise ValueError(f"Invalid serial DMM URI (missing port): {spec!r}")
        return ScpiSerialDmm(port_path, baud=baud, timeout=timeout, nplc=nplc)
    raise ValueError(
        f"Unsupported --dmm spec {spec!r}. "
        f"Use scpi://<ip>[:5025], usb, usbtmc://auto, usbtmc:///dev/usbtmc0, serial://<port>?baud=115200, or manual."
    )


# ---------------------------------------------------------------------------
# Modbus helpers (matching jw_hvb_selfcal.py conventions)
# ---------------------------------------------------------------------------
def connect_modbus(port: str, slave: int, baud: int, timeout: float):
    if minimalmodbus is None:
        raise RuntimeError(
            "minimalmodbus is not installed. Run: pip install -r requirements.txt"
        )
    instr = minimalmodbus.Instrument(port, slave)
    instr.serial.baudrate = baud
    instr.serial.timeout = timeout
    instr.mode = minimalmodbus.MODE_RTU
    instr.clear_buffers_before_each_transaction = True
    instr.close_port_after_each_call = False
    return instr


def _with_retries(fn):
    retry_excs = (OSError,) if minimalmodbus is None else (minimalmodbus.ModbusException, OSError)
    last_exc = None
    for _ in range(RETRIES):
        try:
            return fn()
        except retry_excs as exc:
            last_exc = exc
            time.sleep(RETRY_BACKOFF_S)
    raise last_exc


def read_input(instr, addr, signed=False):
    return _with_retries(lambda: instr.read_register(addr, 0, functioncode=4, signed=signed))


def read_input32(instr, addr_hi, signed=True):
    hi, lo = _with_retries(lambda: instr.read_registers(addr_hi, 2, functioncode=4))
    val = (hi << 16) | lo
    if signed and val >= 0x80000000:
        return val - 0x100000000
    return val


def read_holding(instr, addr, signed=False):
    return _with_retries(lambda: instr.read_register(addr, 0, functioncode=3, signed=signed))


def read_holding_regs(instr, addr, count):
    return _with_retries(lambda: instr.read_registers(addr, count, functioncode=3))


def read_holding32(instr, addr_hi, signed=True):
    hi, lo = read_holding_regs(instr, addr_hi, 2)
    val = (hi << 16) | lo
    if signed and val >= 0x80000000:
        return val - 0x100000000
    return val


def write_holding(instr, addr, value, signed=False):
    _with_retries(lambda: instr.write_register(
        addr, value, number_of_decimals=0, functioncode=6, signed=signed))


def write_holding_regs(instr, addr, values):
    vals = [int(v) & 0xFFFF for v in values]
    _with_retries(lambda: instr.write_registers(addr, vals))


def int32_to_regs(value, signed=True):
    v = int(value)
    if signed:
        if v < -0x80000000 or v > 0x7FFFFFFF:
            raise ValueError(f"int32 out of range: {value}")
        u = v & 0xFFFFFFFF
    else:
        if v < 0 or v > 0xFFFFFFFF:
            raise ValueError(f"uint32 out of range: {value}")
        u = v
    return [(u >> 16) & 0xFFFF, u & 0xFFFF]


def write_holding32(instr, addr_hi, value, signed=True):
    write_holding_regs(instr, addr_hi, int32_to_regs(value, signed=signed))


def write_cal_axis(instr, k_hi_addr, k, k_exp, b):
    regs = (
        int32_to_regs(k, signed=False)
        + int32_to_regs(b, signed=True)
        + [int(k_exp) & 0xFFFF]
    )
    write_holding_regs(instr, k_hi_addr, regs)


def read_board_info(instr):
    proto_major = read_input(instr, SYS_PROTO_MAJOR)
    proto_minor = read_input(instr, SYS_PROTO_MINOR)
    variant = read_input(instr, SYS_VARIANT_ID)
    supported_ch = read_input(instr, SYS_SUPPORTED_CH) or 0
    fw_raw = read_input32(instr, SYS_FW_VERSION_HI, signed=False)
    fw_ver = f"{(fw_raw >> 24) & 0xFF}.{(fw_raw >> 16) & 0xFF}.{fw_raw & 0xFFFF}"
    current_unit_exp = -12
    voltage_unit_exp = -3
    if (proto_major, proto_minor) >= (3, 2):
        current_unit_exp = read_input(instr, SYS_CURRENT_UNIT_EXP, signed=True)
    if (proto_major, proto_minor) >= (4, 0):
        voltage_unit_exp = read_input(instr, SYS_VOLTAGE_UNIT_EXP, signed=True)
    hw_rev = None
    if (proto_major, proto_minor) >= (3, 3):
        hw_rev = read_input(instr, SYS_BOARD_HW_REV)
    return {
        "protocol": f"{proto_major}.{proto_minor}",
        "proto_major": proto_major,
        "proto_minor": proto_minor,
        "variant_id": variant,
        "supported_channels": supported_ch,
        "fw_version": fw_ver,
        "fw_version_hex": f"0x{fw_raw:08X}",
        "current_unit_exp": current_unit_exp,
        "voltage_unit_exp": voltage_unit_exp,
        "hw_rev": hw_rev,
    }


def check_board_is_jw_hvb(instr):
    info = read_board_info(instr)
    if info["proto_major"] != 4:
        raise RuntimeError(
            f"Connected board reports protocol v{info['protocol']}, "
            f"expected v4.x. Aborting."
        )
    if info["variant_id"] != JW_HVB_VARIANT_ID:
        raise RuntimeError(
            f"Connected board reports VARIANT_ID={info['variant_id']}, "
            f"not {JW_HVB_VARIANT_ID} (jw_hvb). Aborting."
        )
    return info


# ---------------------------------------------------------------------------
# Math & fitting helpers
# ---------------------------------------------------------------------------
def apply_gain(raw, k, k_exp):
    return raw * k * (10.0 ** k_exp)


def dac_code_for_voltage_raw(target_v_raw, out_k, out_k_exp, out_b):
    code = round(apply_gain(target_v_raw, out_k, out_k_exp) + out_b)
    return max(0, min(65535, code))


def least_squares(xs, ys):
    n = len(xs)
    if n < 2:
        raise ValueError("least_squares requires at least 2 points")
    sum_x = sum(xs)
    sum_y = sum(ys)
    sum_xy = sum(x * y for x, y in zip(xs, ys))
    sum_xx = sum(x * x for x in xs)
    denom = n * sum_xx - sum_x * sum_x
    if denom == 0:
        raise ValueError("degenerate fit (all x values identical)")
    slope = (n * sum_xy - sum_x * sum_y) / denom
    intercept = (sum_y - slope * sum_x) / n
    residuals = [y - (slope * x + intercept) for x, y in zip(xs, ys)]
    return slope, intercept, max(abs(r) for r in residuals), residuals


def k_kexp_from_gain(gain, k_exp_hint=None):
    """Pick 9-digit uint32 mantissa k (1..999999999) + int16 k_exp (-12..4)
    maximizing significant digits while matching Psb::Calibration v4 encoding."""
    if gain <= 0:
        raise ValueError(f"Calibration gain must be positive, got {gain}")
    for k_exp in range(MIN_CAL_K_EXP, MAX_CAL_K_EXP + 1):
        d = 10.0 ** (-k_exp) if k_exp <= 0 else (1.0 / (10.0 ** k_exp))
        k = round(gain * d)
        if 1 <= k <= MAX_CAL_K_MANTISSA:
            return k, k_exp
    raise ValueError(f"Gain {gain} outside 9-digit mantissa range at exp [{MIN_CAL_K_EXP}, {MAX_CAL_K_EXP}]")


# ---------------------------------------------------------------------------
# Calibration session primitives
# ---------------------------------------------------------------------------
def unlock_calibration(instr):
    write_holding(instr, EXT_CAL_UNLOCK, CAL_UNLOCK_STEP1)
    write_holding(instr, EXT_CAL_UNLOCK, CAL_UNLOCK_STEP2)
    write_holding(instr, SYS_OPERATING_MODE, OPERATING_MODE_CALIBRATION)
    mode = read_input(instr, SYS_ACTIVE_MODE)
    if mode != OPERATING_MODE_CALIBRATION:
        raise RuntimeError(f"Expected Calibration mode (2), board reports {mode}")


def exit_calibration(instr):
    write_holding(instr, EXT_CAL_EXIT, 1)


def _decode_cal_axis(regs):
    k = ((regs[0] & 0xFFFF) << 16) | (regs[1] & 0xFFFF)
    b_u = ((regs[2] & 0xFFFF) << 16) | (regs[3] & 0xFFFF)
    b = b_u - 0x100000000 if b_u >= 0x80000000 else b_u
    exp_u = regs[4] & 0xFFFF
    exp = exp_u - 0x10000 if exp_u >= 0x8000 else exp_u
    return k, exp, b


def read_channel_cal(instr, ch):
    out_regs = read_holding_regs(instr, CH_OUTPUT_CAL_K_HI(ch), 5)
    v_regs = read_holding_regs(instr, CH_MEASURED_V_CAL_K_HI(ch), 5)
    i_regs = read_holding_regs(instr, CH_MEASURED_I_CAL_K_HI(ch), 5)
    out_k, out_exp, out_b = _decode_cal_axis(out_regs)
    v_k, v_exp, v_b = _decode_cal_axis(v_regs)
    i_k, i_exp, i_b = _decode_cal_axis(i_regs)
    return {
        "out_k": out_k,
        "out_k_exp": out_exp,
        "out_b": out_b,
        "v_k": v_k,
        "v_k_exp": v_exp,
        "v_b": v_b,
        "i_k": i_k,
        "i_k_exp": i_exp,
        "i_b": i_b,
    }


def wait_for_stable_voltage(instr, ch, timeout_s, poll_s, tolerance_frac,
                            tolerance_floor, stable_needed):
    """Poll raw ADC voltage after a DAC step until consecutive polls agree."""
    t0 = time.monotonic()
    deadline = t0 + timeout_s
    prev = None
    stable = 0
    last = None
    while time.monotonic() < deadline:
        write_holding(instr, CH_CAL_SAMPLE_CMD(ch), 1)
        status = read_input(instr, CH_STATUS(ch))
        if status is not None and (status & STATUS_MEASUREMENT_STALE):
            time.sleep(poll_s)
            continue
        v = read_input32(instr, CH_RAW_ADC_VOLTAGE_HI(ch))
        last = v
        tolerance = max(tolerance_floor, abs(v) * tolerance_frac)
        if prev is not None and abs(v - prev) <= tolerance:
            stable += 1
            if stable >= stable_needed:
                return v, True
        else:
            stable = 0
        prev = v
        time.sleep(poll_s)
    return last, False


def sample_point(instr, ch, n_samples, inter_sample_s, dmm=None):
    """Trigger n_samples raw ADC readings (and paired DMM readings if dmm is given)."""
    vs, ins, dmms = [], [], []
    for i in range(n_samples):
        write_holding(instr, CH_CAL_SAMPLE_CMD(ch), 1)
        status = read_input(instr, CH_STATUS(ch))
        if status is None or not (status & STATUS_MEASUREMENT_STALE):
            raw_v = read_input32(instr, CH_RAW_ADC_VOLTAGE_HI(ch))
            raw_i = read_input32(instr, CH_RAW_ADC_CURRENT_HI(ch))
            if dmm is not None:
                dmm_vals = dmm.read_dcv(n_samples=1)
                dmms.append(dmm_vals[0])
            vs.append(raw_v)
            ins.append(raw_i)
        if i < n_samples - 1 and inter_sample_s > 0:
            time.sleep(inter_sample_s)
    return vs, ins, dmms


def ramp_down_channel(instr, ch, visited_codes, step_delay_s):
    """Step back down through visited DAC codes in reverse order before
    zeroing and disabling output, avoiding an abrupt HV drop."""
    interrupted = None
    descent = sorted({c for c in visited_codes[:-1] if c > 0}, reverse=True)
    for code in descent:
        try:
            print(f"    <- ramping down CH{ch} to DAC code {code}...")
            write_holding(instr, CH_CAL_DAC_CODE(ch), code)
            if step_delay_s > 0:
                time.sleep(step_delay_s)
        except KeyboardInterrupt as exc:
            interrupted = exc
            print(f"    WARNING: ramp-down interrupted at {code} — forcing immediate zero & disable")
            break
        except Exception as exc:
            print(f"    WARNING: ramp-down step to {code} failed: {exc}")
    try:
        if visited_codes:
            print(f"    <- ramping down CH{ch} to DAC code 0...")
        write_holding(instr, CH_CAL_DAC_CODE(ch), 0)
        if interrupted is None and visited_codes and step_delay_s > 0:
            time.sleep(step_delay_s)
    except KeyboardInterrupt as exc:
        interrupted = exc
    except Exception as exc:
        print(f"    WARNING: failed to zero CH{ch} DAC code: {exc}")
    try:
        write_holding(instr, CH_CAL_OUTPUT_ENABLE(ch), 0)
    except KeyboardInterrupt as exc:
        interrupted = exc
    except Exception as exc:
        print(f"    WARNING: failed to disable CH{ch} cal output: {exc}")
    if interrupted is not None:
        raise interrupted


# ---------------------------------------------------------------------------
# 2-Step Instrumental Calibration Core
# ---------------------------------------------------------------------------
def fit_meas_v(raw_v_means, dmm_v_means, v_k_exp_hint, max_residual_v, voltage_unit_exp=-3):
    """Fit measured_v_raw = raw_v * v_k * 10^v_k_exp + v_b against DMM truth."""
    v_lsb = 10.0 ** voltage_unit_exp
    dmm_v_raw = [v / v_lsb for v in dmm_v_means]
    slope, intercept, max_resid_raw, resids_raw = least_squares(raw_v_means, dmm_v_raw)
    v_k, v_k_exp = k_kexp_from_gain(slope, v_k_exp_hint)
    v_b = round(intercept)
    max_resid_v = max_resid_raw * v_lsb
    resids_v = [r * v_lsb for r in resids_raw]

    ok = True
    reason = None
    if not (-0x80000000 <= v_b <= 0x7FFFFFFF):
        ok = False
        reason = f"v_cal_b={v_b} out of int32 range"
    elif max_resid_v > max_residual_v:
        ok = False
        reason = f"meas-v max residual {max_resid_v:.2f} V exceeds {max_residual_v:.2f} V"
    return {
        "ok": ok,
        "reason": reason,
        "v_k": v_k,
        "v_k_exp": v_k_exp,
        "v_b": v_b,
        "max_resid_v": max_resid_v,
        "residuals_v": resids_v,
    }


def fit_out_cal(unloaded_v_true_raw, dac_codes, out_k_exp_hint, max_residual_v, voltage_unit_exp=-3):
    """Fit raw_dac = target_v_raw * out_k * 10^out_k_exp + out_b from unloaded sweep."""
    v_lsb = 10.0 ** voltage_unit_exp
    slope, intercept, max_resid_dac, resids_dac = least_squares(unloaded_v_true_raw, dac_codes)
    out_k, out_k_exp = k_kexp_from_gain(slope, out_k_exp_hint)
    out_b = round(intercept)
    # Convert DAC-code residual into equivalent voltage error (volts)
    max_resid_v = (max_resid_dac / slope) * v_lsb if slope > 0 else float("inf")
    resids_v = [(r / slope) * v_lsb if slope > 0 else float("inf") for r in resids_dac]

    ok = True
    reason = None
    if not (-0x80000000 <= out_b <= 0x7FFFFFFF):
        ok = False
        reason = f"out_cal_b={out_b} out of int32 range"
    elif max_resid_v > max_residual_v:
        ok = False
        reason = f"out max residual {max_resid_v:.2f} V exceeds {max_residual_v:.2f} V"
    return {
        "ok": ok,
        "reason": reason,
        "out_k": out_k,
        "out_k_exp": out_k_exp,
        "out_b": out_b,
        "max_resid_v": max_resid_v,
        "residuals_v": resids_v,
    }


def evaluate_unloaded_i_offset(raw_i_means, i_k, i_k_exp, i_b_old,
                               load_suspect_fraction=DEFAULT_LOAD_SUSPECT_FRACTION,
                               current_unit_exp=-12):
    """Check real-load guard in physical Amps (0.05 * 6.5535 uA) and derive unloaded i_cal_b.
    i_cal_k and i_cal_k_exp are NEVER modified."""
    i_lsb_a = 10.0 ** current_unit_exp
    load_threshold_a = load_suspect_fraction * 6.5535e-6
    calibrated_old_a = [(apply_gain(r, i_k, i_k_exp) + i_b_old) * i_lsb_a for r in raw_i_means]
    offending = [ci for ci in calibrated_old_a if abs(ci) > load_threshold_a]
    i_span_a = max(calibrated_old_a) - min(calibrated_old_a)
    spread_suspect = i_span_a > load_threshold_a

    implied_b = [-apply_gain(r, i_k, i_k_exp) for r in raw_i_means]
    i_b_new = round(implied_b[0])
    i_spread = max(implied_b) - min(implied_b)

    if offending or spread_suspect:
        return {
            "ok": False,
            "reason": (
                f"real load suspected (max |I|={max(abs(c) for c in calibrated_old_a)*1e9:.1f} nA, "
                f"spread={i_span_a*1e9:.1f} nA, threshold={load_threshold_a*1e9:.1f} nA)"
            ),
            "i_b": None,
            "implied_b_per_point": [round(b) for b in implied_b],
            "i_spread": i_spread,
        }
    if not (-0x80000000 <= i_b_new <= 0x7FFFFFFF):
        return {
            "ok": False,
            "reason": f"i_cal_b={i_b_new} out of int32 range",
            "i_b": None,
            "implied_b_per_point": [round(b) for b in implied_b],
            "i_spread": i_spread,
        }
    return {
        "ok": True,
        "reason": None,
        "i_b": i_b_new,
        "implied_b_per_point": [round(b) for b in implied_b],
        "i_spread": i_spread,
    }


def calibrate_channel(instr, dmm, ch, args, dry_run=False, input_fn=input):
    """Run the complete 2-step instrumental voltage calibration + unloaded i_cal_b
    for a single jw_hvb channel."""
    caps = read_input(instr, CH_CAPABILITIES(ch))
    if caps is None or not (caps & CH_CAP_RAW_OUTPUT_DRIVE):
        print(f"  CH{ch}: SKIP — no RAW_OUTPUT_DRIVE capability")
        return None
    if not (caps & CH_CAP_VOLTAGE_MEASUREMENT) or not (caps & CH_CAP_CURRENT_MEASUREMENT):
        print(f"  CH{ch}: SKIP — missing voltage/current measurement capability")
        return None

    v_exp = getattr(args, "voltage_unit_exp", -3)
    i_exp = getattr(args, "current_unit_exp", -12)
    v_lsb = 10.0 ** v_exp
    before_cal = read_channel_cal(instr, ch)
    points_v_raw = [round(f * args.max_voltage_raw) for f in args.fractions]
    dac_codes = [
        dac_code_for_voltage_raw(v, before_cal["out_k"], before_cal["out_k_exp"], before_cal["out_b"])
        for v in points_v_raw
    ]

    print(f"\n  CH{ch} plan (existing out_cal: k={before_cal['out_k']} "
          f"exp={before_cal['out_k_exp']} b={before_cal['out_b']}):")
    for v_raw, code, n in zip(points_v_raw, dac_codes, args.samples_per_point):
        print(f"    {v_raw * v_lsb:7.1f} V -> DAC code {code:5d}  ({n} samples)")

    if dry_run:
        print("  Dry run — no output commanded, nothing written.")
        return None

    # ---- STEP 1: meas-v with DMM connected (HI -> TP4, LO -> GND1) ----
    print(f"\n  === CH{ch} STEP 1/2: Voltage Measurement (meas-v) ===")
    print("  CHECK WIRING BEFORE ENERGIZING:")
    print(f"    - Use 2000 V-rated DMM leads.")
    print(f"    - Connect DMM HI -> CH{ch} TP4 (Vout+)")
    print(f"    - Connect DMM LO -> CH{ch} isolated GND1 (M1 pin 2 HGND / R23/R29 GND1)")
    print(f"      *** NEVER connect LO to TP6 (Vout-) or digital GND! ***")
    print(f"    - About to drive CH{ch} up to {max(points_v_raw) * v_lsb:.1f} V.")
    if not args.yes:
        resp = input_fn(f"  Type 'yes' to run CH{ch} Step 1 (meas-v), anything else skips CH{ch}: ")
        if resp.strip().lower() != "yes":
            print(f"  CH{ch}: skipped.")
            return None

    if args.step1_countdown_s > 0:
        for sec in range(args.step1_countdown_s, 0, -1):
            print(f"  Energizing CH{ch} Step 1 in {sec}s...", flush=True)
            time.sleep(1.0)
        print("\a  ENERGIZING CH%d NOW!" % ch, flush=True)

    dmm.configure_dcv(range_v=args.dmm_range_v, nplc=args.dmm_nplc)
    write_holding(instr, CH_CAL_OUTPUT_ENABLE(ch), 1)
    step1_raw_v, step1_dmm_v, step1_points = [], [], []
    visited_codes = []
    try:
        for v_raw, code, n in zip(points_v_raw, dac_codes, args.samples_per_point):
            write_holding(instr, CH_CAL_DAC_CODE(ch), code)
            visited_codes.append(code)
            print(f"    [Step 1] -> ~{v_raw * v_lsb:.1f} V (DAC {code}), settling...")
            settled_v, settled = wait_for_stable_voltage(
                instr, ch, args.settle_timeout_s, args.settle_poll_s,
                args.settle_tolerance_frac, args.settle_tolerance_floor,
                args.settle_stable_count,
            )
            if not settled:
                print(f"    WARNING: CH{ch} did not stabilize within {args.settle_timeout_s:.0f}s "
                      f"(last raw_v={settled_v}) — sampling anyway.")
            vs, ins, dmms = sample_point(instr, ch, n, args.inter_sample_s, dmm=dmm)
            if not vs or not dmms:
                print(f"    ERROR: no valid samples at DAC {code}, aborting CH{ch}")
                step1_raw_v = []
                break
            mean_v = statistics.mean(vs)
            mean_i = statistics.mean(ins)
            mean_dmm = statistics.mean(dmms)
            step1_raw_v.append(mean_v)
            step1_dmm_v.append(mean_dmm)
            step1_points.append({
                "nominal_v": v_raw * v_lsb,
                "dac_code": code,
                "settled": settled,
                "n_samples": len(vs),
                "raw_v_mean": mean_v,
                "raw_i_mean": mean_i,
                "dmm_v_mean": mean_dmm,
            })
            print(f"       DMM={mean_dmm:8.3f} V  raw_v={mean_v:10.1f}  (n={len(vs)})")
    finally:
        ramp_down_channel(instr, ch, visited_codes, args.ramp_down_step_s)
        if args.step1_countdown_s > 0:
            print(f"\a  CH{ch} Step 1 COMPLETE — HV is OFF (0 V), safe to release probes.", flush=True)

    if len(step1_raw_v) < 2:
        print(f"  CH{ch}: insufficient Step 1 points — aborting channel.")
        return None

    v_fit = fit_meas_v(
        step1_raw_v, step1_dmm_v, before_cal["v_k_exp"], args.max_residual_v,
        voltage_unit_exp=v_exp,
    )
    for pt, r_v in zip(step1_points, v_fit["residuals_v"]):
        pt["residual_v"] = r_v
    print(f"\n  CH{ch} Step 1 meas-v fit: k={v_fit['v_k']} exp={v_fit['v_k_exp']} "
          f"b={v_fit['v_b']}  (was {before_cal['v_k']}, {before_cal['v_k_exp']}, "
          f"{before_cal['v_b']})  max_resid={v_fit['max_resid_v']:.3f} V")
    if not v_fit["ok"]:
        print(f"  CH{ch}: Step 1 FAILED gate ({v_fit['reason']}) — NOT committing.")
        return None

    # Commit meas-v immediately (output is already disabled & zeroed by finally)
    write_cal_axis(instr, CH_MEASURED_V_CAL_K_HI(ch), v_fit["v_k"], v_fit["v_k_exp"], v_fit["v_b"])
    write_holding(instr, CH_CAL_COMMIT_CMD(ch), 1)
    print(f"  CH{ch}: Step 1 meas-v committed to NVS.")

    # ---- INTERACTIVE DISCONNECT BARRIER ----
    print(f"\n  === CH{ch} DISCONNECT BARRIER (Before Step 2: Unloaded out + i_cal_b) ===")
    print(f"  CH{ch} HV output is OFF (0 V).")
    print(f"  1. DISCONNECT the DMM leads (10–25 MOhm) from CH{ch} TP4 and GND1.")
    print(f"  2. DISCONNECT any 1 GOhm / 2 GOhm test load so CH{ch} is completely unloaded.")
    if not args.yes:
        while True:
            resp = input_fn(f"  Type 'yes' once CH{ch} is completely UNLOADED (or 'skip' to stop after Step 1): ")
            ans = resp.strip().lower()
            if ans == "skip":
                print(f"  CH{ch}: Step 2 skipped by operator (Step 1 meas-v remains committed).")
                return {
                    "ch": ch,
                    "before": before_cal,
                    "step1_meas_v": v_fit,
                    "step1_points": step1_points,
                    "step2_out": None,
                    "step2_i_offset": None,
                    "step2_points": [],
                    "committed_meas_v": True,
                    "committed_out": False,
                    "committed_i_b": False,
                    "post_cal": None,
                }
            if ans == "yes":
                if not isinstance(dmm, ManualDmm):
                    try:
                        check_v = dmm.read_dcv(n_samples=1)[0]
                        if abs(check_v) > args.dmm_disconnect_max_v:
                            print(f"  WARNING: DMM still reads {check_v:.2f} V "
                                  f"(> {args.dmm_disconnect_max_v:.1f} V)! Please verify DMM is disconnected.")
                            continue
                        print(f"  DMM disconnect check OK ({check_v:+.3f} V).")
                    except DmmError as exc:
                        print(f"  WARNING: DMM disconnect check failed ({exc}); proceeding on operator confirmation.")
                break

    # Refresh firmware's 300 s calibration watchdog after interactive wiring prompt.
    if not args.yes:
        unlock_calibration(instr)

    # ---- STEP 2: Unloaded out_cal + unloaded i_cal_b ----
    print(f"\n  === CH{ch} STEP 2/2: Unloaded Output (out) + Current Offset (i_cal_b) ===")
    write_holding(instr, CH_CAL_OUTPUT_ENABLE(ch), 1)
    step2_true_v_raw, step2_dac_codes, step2_raw_i, step2_points = [], [], [], []
    visited_codes = []
    try:
        for v_raw, code, n in zip(points_v_raw, dac_codes, args.samples_per_point):
            write_holding(instr, CH_CAL_DAC_CODE(ch), code)
            visited_codes.append(code)
            print(f"    [Step 2] -> DAC {code} (nominal ~{v_raw * v_lsb:.1f} V unloaded), settling...")
            settled_v, settled = wait_for_stable_voltage(
                instr, ch, args.settle_timeout_s, args.settle_poll_s,
                args.settle_tolerance_frac, args.settle_tolerance_floor,
                args.settle_stable_count,
            )
            if not settled:
                print(f"    WARNING: CH{ch} did not stabilize within {args.settle_timeout_s:.0f}s "
                      f"(last raw_v={settled_v}) — sampling anyway.")
            vs, ins, _ = sample_point(instr, ch, n, args.inter_sample_s, dmm=None)
            if not vs:
                print(f"    ERROR: no valid samples at DAC {code}, aborting Step 2")
                step2_true_v_raw = []
                break
            mean_v = statistics.mean(vs)
            mean_i = statistics.mean(ins)
            true_v_raw = apply_gain(mean_v, v_fit["v_k"], v_fit["v_k_exp"]) + v_fit["v_b"]
            step2_true_v_raw.append(true_v_raw)
            step2_dac_codes.append(code)
            step2_raw_i.append(mean_i)
            step2_points.append({
                "nominal_v": v_raw * v_lsb,
                "dac_code": code,
                "settled": settled,
                "n_samples": len(vs),
                "raw_v_mean": mean_v,
                "raw_i_mean": mean_i,
                "true_unloaded_v": true_v_raw * v_lsb,
            })
            print(f"       V_true(unloaded)={true_v_raw * v_lsb:8.3f} V  raw_v={mean_v:10.1f}  "
                  f"raw_i={mean_i:8.1f}  (n={len(vs)})")
    finally:
        ramp_down_channel(instr, ch, visited_codes, args.ramp_down_step_s)

    out_fit = None
    i_fit = None
    committed_out = False
    committed_i_b = False

    if len(step2_true_v_raw) >= 2:
        out_fit = fit_out_cal(
            step2_true_v_raw, step2_dac_codes, before_cal["out_k_exp"], args.max_residual_v,
            voltage_unit_exp=v_exp,
        )
        for pt, r_v in zip(step2_points, out_fit["residuals_v"]):
            pt["residual_v"] = r_v
        print(f"\n  CH{ch} Step 2 out fit: k={out_fit['out_k']} exp={out_fit['out_k_exp']} "
              f"b={out_fit['out_b']}  (was {before_cal['out_k']}, {before_cal['out_k_exp']}, "
              f"{before_cal['out_b']})  max_resid={out_fit['max_resid_v']:.3f} V")
        if not out_fit["ok"]:
            print(f"  CH{ch}: Step 2 out FAILED gate ({out_fit['reason']}) — skipping out_cal.")

        i_fit = evaluate_unloaded_i_offset(
            step2_raw_i, before_cal["i_k"], before_cal["i_k_exp"], before_cal["i_b"],
            load_suspect_fraction=args.load_suspect_fraction,
            current_unit_exp=i_exp,
        )
        if i_fit["ok"]:
            print(f"  CH{ch} Step 2 unloaded i_cal_b={i_fit['i_b']}  (was {before_cal['i_b']}, "
                  f"i_cal_k={before_cal['i_k']} exp={before_cal['i_k_exp']} unchanged; "
                  f"per-point implied={i_fit['implied_b_per_point']}, spread={i_fit['i_spread']:.0f})")
        else:
            print(f"  CH{ch}: Step 2 i_cal_b SKIPPED ({i_fit['reason']}) — "
                  f"i_cal_k/b left unchanged.")

        allow_loaded_out = bool(getattr(args, "allow_loaded_step2_out", False))
        if out_fit and out_fit["ok"] and i_fit and not i_fit["ok"] and not allow_loaded_out:
            out_fit["ok"] = False
            out_fit["reason"] = (
                f"Blocked Step 2 out_cal commit: unloaded current check failed ({i_fit['reason']}) — "
                "DMM or load resistor may still be attached (pass --allow-loaded-step2-out to override)."
            )
            print(f"  CH{ch}: {out_fit['reason']}")

        if (out_fit and out_fit["ok"]) or (i_fit and i_fit["ok"]):
            if out_fit and out_fit["ok"]:
                write_cal_axis(
                    instr, CH_OUTPUT_CAL_K_HI(ch), out_fit["out_k"], out_fit["out_k_exp"], out_fit["out_b"]
                )
                committed_out = True
            if i_fit and i_fit["ok"]:
                write_holding32(instr, CH_MEASURED_I_CAL_B_HI(ch), i_fit["i_b"], signed=True)
                committed_i_b = True
            write_holding(instr, CH_CAL_COMMIT_CMD(ch), 1)
            print(f"  CH{ch}: Step 2 committed to NVS (out={committed_out}, i_cal_b={committed_i_b}).")

    return {
        "ch": ch,
        "before": before_cal,
        "step1_meas_v": v_fit,
        "step1_points": step1_points,
        "step2_out": out_fit,
        "step2_i_offset": i_fit,
        "step2_points": step2_points,
        "committed_meas_v": True,
        "committed_out": committed_out,
        "committed_i_b": committed_i_b,
        "post_cal": None,
        "current_verify": None,
        "current_unit_exp": i_exp,
    }


# ---------------------------------------------------------------------------
# Post-calibration verification & optional Step 3 current linearity check
# ---------------------------------------------------------------------------
def verify_post_cal(instr, plans, current_unit_exp, settle_s, voltage_unit_exp=-3):
    """After exiting Calibration Mode, read back all 30 calibration words (3x 5-word triples)
    and verify Normal-mode 0 V status & freshness."""
    if not plans:
        return
    if settle_s > 0:
        time.sleep(settle_s)
    print("\nPost-calibration Normal-mode verification (0.0 V OFF):")
    v_lsb = 10.0 ** voltage_unit_exp
    i_scale_na = 10.0 ** (current_unit_exp + 9)
    for plan in plans:
        ch = plan["ch"]
        rb = read_channel_cal(instr, ch)
        status = read_input(instr, CH_STATUS(ch))
        meas_v_raw = read_input32(instr, CH_MEASURED_VOLTAGE_HI(ch), signed=True)
        meas_i_raw = read_input32(instr, CH_MEASURED_CURRENT_HI(ch), signed=True)

        readback_ok = True
        if plan["committed_meas_v"]:
            vf = plan["step1_meas_v"]
            readback_ok &= (rb["v_k"] == vf["v_k"] and rb["v_k_exp"] == vf["v_k_exp"]
                            and rb["v_b"] == vf["v_b"])
        if plan["committed_out"]:
            of = plan["step2_out"]
            readback_ok &= (rb["out_k"] == of["out_k"] and rb["out_k_exp"] == of["out_k_exp"]
                            and rb["out_b"] == of["out_b"])
        if plan["committed_i_b"]:
            readback_ok &= (rb["i_b"] == plan["step2_i_offset"]["i_b"])

        stale = bool(status & STATUS_MEASUREMENT_STALE)
        meas_v = meas_v_raw * v_lsb
        meas_i_na = meas_i_raw * i_scale_na

        plan["post_cal"] = {
            **rb,
            "readback_ok": readback_ok,
            "status_hex": f"0x{status:04X}",
            "status": status,
            "meas_stale": stale,
            "meas_v_raw": meas_v_raw,
            "meas_v": meas_v,
            "meas_i_raw": meas_i_raw,
            "meas_i_na": meas_i_na,
        }
        rb_tag = "OK" if readback_ok else "MISMATCH"
        stale_tag = "STALE!" if stale else "fresh"
        print(f"  CH{ch}: readback={rb_tag}  status=0x{status:04X} ({stale_tag})  "
              f"V={meas_v:+.3f} V  I={meas_i_na:+.3f} nA")


def parse_verify_current_map(spec: str, channels: list) -> dict:
    """Parse --verify-current spec: either a single float (e.g. '1e9') applied
    to all channels, or per-channel '0:1e9,1:2e9'."""
    if not spec:
        return {}
    if ":" not in spec:
        ohms = float(spec)
        if ohms <= 0:
            raise ValueError(f"Load resistance must be positive, got {ohms}")
        return {ch: ohms for ch in channels}
    result = {}
    for item in spec.split(","):
        ch_str, r_str = item.split(":", 1)
        ohms = float(r_str)
        if ohms <= 0:
            raise ValueError(f"Load resistance must be positive, got {ohms}")
        result[int(ch_str.strip())] = ohms
    return result


def verify_current_load(instr, ch, load_ohms, fractions, max_voltage,
                        current_unit_exp, tol_pct=7.0, settle_s=4.0,
                        yes=False, input_fn=input, voltage_unit_exp=-3):
    """Optional Step 3 (Normal mode, verify-only): sweep target voltages across
    a known HV load resistor (e.g. RI80 1 GOhm / 2 GOhm +/-5%) and check that
    Measured I tracks Measured V / R within tolerance. Never touches i_cal_k."""
    print(f"\n  === CH{ch} STEP 3 (Optional): Current Linearity Verification ({load_ohms/1e9:g} GOhm) ===")
    if not yes:
        resp = input_fn(
            f"  Connect {load_ohms/1e9:g} GOhm HV load across CH{ch} TP4–TP6 and type 'yes' "
            f"(anything else skips): "
        )
        if resp.strip().lower() != "yes":
            print(f"  CH{ch}: Step 3 skipped.")
            return None

    v_lsb = 10.0 ** voltage_unit_exp
    i_scale_a = 10.0 ** current_unit_exp
    points = []
    all_pass = True
    try:
        for frac in fractions:
            target_v = round(frac * max_voltage, 3)
            write_holding32(instr, CH_CFG_TARGET_VOLTAGE_HI(ch), round(target_v / v_lsb), signed=True)
            write_holding(instr, CH_OUTPUT_ACTION_CMD(ch), OUTPUT_ACTION_ENABLE)
            # Wait for ramp to finish (up to 60s) before settling
            for _ in range(120):
                st = read_input(instr, CH_STATUS(ch))
                if st is not None and not (st & STATUS_RAMPING):
                    break
                time.sleep(0.5)
            time.sleep(settle_s)
            meas_v = read_input32(instr, CH_MEASURED_VOLTAGE_HI(ch), signed=True) * v_lsb
            meas_i_a = read_input32(instr, CH_MEASURED_CURRENT_HI(ch), signed=True) * i_scale_a
            expected_i_a = meas_v / load_ohms
            err_pct = ((meas_i_a - expected_i_a) / expected_i_a * 100.0) if expected_i_a > 0 else 0.0
            passed = abs(err_pct) <= tol_pct
            all_pass &= passed
            points.append({
                "target_v": target_v,
                "meas_v": meas_v,
                "meas_i_na": meas_i_a * 1e9,
                "expected_i_na": expected_i_a * 1e9,
                "err_pct": err_pct,
                "pass": passed,
            })
            print(f"    target={target_v:7.3f} V  V={meas_v:8.3f} V  "
                  f"I={meas_i_a*1e9:8.3f} nA  exp={expected_i_a*1e9:8.3f} nA  "
                  f"err={err_pct:+5.2f}%  {'PASS' if passed else 'FAIL'}")
    finally:
        interrupted = None
        try:
            write_holding(instr, CH_OUTPUT_ACTION_CMD(ch), OUTPUT_ACTION_DISABLE_GRACEFUL)
            write_holding32(instr, CH_CFG_TARGET_VOLTAGE_HI(ch), 0, signed=True)
            for _ in range(360):
                st = read_input(instr, CH_STATUS(ch))
                mv = read_input32(instr, CH_MEASURED_VOLTAGE_HI(ch), signed=True) * v_lsb
                if st is not None and not (st & STATUS_OUTPUT_ENABLED) and abs(mv) < 10.0:
                    break
                time.sleep(0.5)
        except KeyboardInterrupt as exc:
            interrupted = exc
            print(f"    WARNING: Step 3 discharge interrupted — forcing DISABLE_IMMEDIATE on CH{ch}")
            try:
                write_holding(instr, CH_OUTPUT_ACTION_CMD(ch), OUTPUT_ACTION_DISABLE_IMMEDIATE)
                write_holding32(instr, CH_CFG_TARGET_VOLTAGE_HI(ch), 0, signed=True)
            except Exception as inner_exc:
                print(f"    WARNING: immediate disable on CH{ch} failed: {inner_exc}")
        except Exception as exc:
            print(f"    WARNING: failed to disable CH{ch} after Step 3: {exc}")
        if interrupted is not None:
            raise interrupted

    return {
        "load_ohms": load_ohms,
        "tolerance_pct": tol_pct,
        "all_pass": all_pass,
        "points": points,
    }


# ---------------------------------------------------------------------------
# Pure-Python SVG Calibration Graph Renderer (zero external dependencies)
# ---------------------------------------------------------------------------
def _svg_line_panel(x0, y0, w, h, title, xs, ys, x_label, y_label,
                    color="#1f6feb", zero_line=True, band_y=None,
                    y_unit="", y_fmt="{:+.3f}"):
    """Render a single clean XY line+marker panel as SVG elements."""
    pad_l, pad_r, pad_t, pad_b = 58, 18, 30, 38
    pw, ph = w - pad_l - pad_r, h - pad_t - pad_b
    px0, py0 = x0 + pad_l, y0 + pad_t

    x_min, x_max = min(xs), max(xs)
    if x_min == x_max:
        x_min -= 1.0
        x_max += 1.0
    x_pad = (x_max - x_min) * 0.08
    x_lo, x_hi = x_min - x_pad, x_max + x_pad

    y_vals = list(ys)
    if zero_line:
        y_vals.append(0.0)
    if band_y is not None:
        y_vals.extend([-band_y, band_y])
    y_min, y_max = min(y_vals), max(y_vals)
    if y_min == y_max:
        y_min -= 1.0
        y_max += 1.0
    y_pad = (y_max - y_min) * 0.18
    y_lo, y_hi = y_min - y_pad, y_max + y_pad

    def sx(v):
        return px0 + (v - x_lo) / (x_hi - x_lo) * pw

    def sy(v):
        return py0 + ph - (v - y_lo) / (y_hi - y_lo) * ph

    elems = [
        f'<rect x="{x0}" y="{y0}" width="{w}" height="{h}" rx="6" fill="#ffffff" stroke="#d0d7de"/>',
        f'<text x="{x0 + w/2:.1f}" y="{y0 + 19:.1f}" text-anchor="middle" '
        f'font-size="12" font-weight="600" fill="#1f2328">{title}</text>',
    ]

    # Optional tolerance band
    if band_y is not None:
        by_top = sy(band_y)
        by_bot = sy(-band_y)
        elems.append(
            f'<rect x="{px0:.1f}" y="{by_top:.1f}" width="{pw:.1f}" '
            f'height="{max(0.0, by_bot - by_top):.1f}" fill="#dafbe1" opacity="0.6"/>'
        )

    # Horizontal grid + Y ticks (5 ticks)
    for idx in range(5):
        yv = y_lo + (y_hi - y_lo) * idx / 4.0
        yy = sy(yv)
        elems.append(f'<line x1="{px0:.1f}" y1="{yy:.1f}" x2="{px0+pw:.1f}" y2="{yy:.1f}" stroke="#eaeef2"/>')
        elems.append(
            f'<text x="{px0 - 6:.1f}" y="{yy + 3.5:.1f}" text-anchor="end" '
            f'font-size="9.5" fill="#57606a">{yv:.2g}</text>'
        )

    # Zero reference line
    if zero_line and y_lo <= 0.0 <= y_hi:
        zy = sy(0.0)
        elems.append(
            f'<line x1="{px0:.1f}" y1="{zy:.1f}" x2="{px0+pw:.1f}" y2="{zy:.1f}" '
            f'stroke="#8c959f" stroke-dasharray="4,3" stroke-width="1.2"/>'
        )

    # X ticks at actual data points
    for xv in xs:
        xx = sx(xv)
        elems.append(f'<line x1="{xx:.1f}" y1="{py0:.1f}" x2="{xx:.1f}" y2="{py0+ph:.1f}" stroke="#f3f4f6"/>')
        elems.append(
            f'<text x="{xx:.1f}" y="{py0 + ph + 14:.1f}" text-anchor="middle" '
            f'font-size="9.5" fill="#57606a">{xv:.0f}</text>'
        )

    # Plot frame & axis labels
    elems.append(f'<rect x="{px0:.1f}" y="{py0:.1f}" width="{pw:.1f}" height="{ph:.1f}" fill="none" stroke="#8c959f"/>')
    elems.append(
        f'<text x="{px0 + pw/2:.1f}" y="{y0 + h - 8:.1f}" text-anchor="middle" '
        f'font-size="10" fill="#57606a">{x_label}</text>'
    )
    elems.append(
        f'<text x="{x0 + 14:.1f}" y="{py0 + ph/2:.1f}" text-anchor="middle" '
        f'font-size="10" fill="#57606a" transform="rotate(-90 {x0 + 14:.1f} {py0 + ph/2:.1f})">{y_label}</text>'
    )

    # Polyline + points + value annotations
    pts_str = " ".join(f"{sx(x):.1f},{sy(y):.1f}" for x, y in zip(xs, ys))
    elems.append(f'<polyline fill="none" stroke="{color}" stroke-width="2" points="{pts_str}"/>')
    for x, y in zip(xs, ys):
        cx, cy = sx(x), sy(y)
        elems.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="3.5" fill="{color}" stroke="#ffffff" stroke-width="1"/>')
        dy = -7 if y >= 0 else 12
        elems.append(
            f'<text x="{cx:.1f}" y="{cy + dy:.1f}" text-anchor="middle" '
            f'font-size="8.5" fill="#24292f">{y_fmt.format(y)}{y_unit}</text>'
        )
    return "\n  ".join(elems)


def render_channel_svg(plan, svg_path):
    """Render a multi-panel SVG summary graph for one channel's calibration/verification."""
    ch = plan["ch"]
    panels = []

    s1 = plan.get("step1_points") or []
    if s1:
        vf = plan["step1_meas_v"]
        panels.append((
            f"CH{ch} Step 1: meas-v Residual (max {vf['max_resid_v']:.3f} V)",
            [p["nominal_v"] for p in s1],
            [p.get("residual_v", 0.0) for p in s1],
            "Nominal Voltage (V)", "Residual (V)", "#1f6feb", True, None, "V", "{:+.2f}",
        ))

    s2 = plan.get("step2_points") or []
    if s2:
        of = plan.get("step2_out") or {}
        panels.append((
            f"CH{ch} Step 2: Unloaded out Residual (max {of.get('max_resid_v', 0.0):.3f} V)",
            [p["nominal_v"] for p in s2],
            [p.get("residual_v", 0.0) for p in s2],
            "Nominal Voltage (V)", "Residual (V)", "#1a7f37", True, None, "V", "{:+.2f}",
        ))
        ifit = plan.get("step2_i_offset")
        if ifit and ifit.get("implied_b_per_point"):
            i_exp = plan.get("current_unit_exp", -12)
            lsb_na = 10.0 ** (i_exp + 9)
            leak_na = [-b * lsb_na for b in ifit["implied_b_per_point"]]
            panels.append((
                f"CH{ch} Step 2: Unloaded Leakage (spread {ifit['i_spread']*lsb_na:.2f} nA)",
                [p["nominal_v"] for p in s2],
                leak_na,
                "Nominal Voltage (V)", "Raw Leakage (nA)", "#8250df", False, None, "", "{:.2f}",
            ))

    cv = plan.get("current_verify")
    if cv and cv.get("points"):
        pts = cv["points"]
        panels.append((
            f"CH{ch} Step 3: Current Linearity ({cv['load_ohms']/1e9:g} GOhm)",
            [p["meas_v"] for p in pts],
            [p["meas_i_na"] for p in pts],
            "Measured Voltage (V)", "Measured Current (nA)", "#0969da", False, None, "", "{:.0f}",
        ))
        panels.append((
            f"CH{ch} Step 3: Current Error vs V/R (tol +/-{cv['tolerance_pct']:g}%)",
            [p["meas_v"] for p in pts],
            [p["err_pct"] for p in pts],
            "Measured Voltage (V)", "Error (%)", "#bf3989", True, cv["tolerance_pct"], "%", "{:+.1f}",
        ))

    if not panels:
        return None

    pw, ph, gap, margin = 420, 230, 16, 16
    cols = 2 if len(panels) > 1 else 1
    rows = math.ceil(len(panels) / cols)
    total_w = margin * 2 + cols * pw + (cols - 1) * gap
    total_h = margin * 2 + rows * ph + (rows - 1) * gap

    body = []
    for idx, p in enumerate(panels):
        r, c = divmod(idx, cols)
        x0 = margin + c * (pw + gap)
        y0 = margin + r * (ph + gap)
        body.append(_svg_line_panel(x0, y0, pw, ph, *p))

    svg = (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{total_w}" height="{total_h}" '
        f'viewBox="0 0 {total_w} {total_h}" font-family="system-ui, -apple-system, sans-serif">\n'
        f'  <rect width="100%" height="100%" fill="#f6f8fa"/>\n  '
        + "\n  ".join(body)
        + "\n</svg>\n"
    )
    pathlib.Path(svg_path).write_text(svg, encoding="utf-8")
    return pathlib.Path(svg_path)


# ---------------------------------------------------------------------------
# Traceable JSON + Markdown Calibration Certificate
# ---------------------------------------------------------------------------
def write_reports(report_dir, board_info, dmm_idn, args, plans):
    ts = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d_%H%M%S")
    out_dir = pathlib.Path(report_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    stem = f"jw_hvb_cal_slave{args.slave}_{ts}"
    json_path = out_dir / f"{stem}.json"
    md_path = out_dir / f"{stem}.md"

    payload = {
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "operator": args.operator,
        "board_serial": args.serial,
        "port": args.port,
        "baud": args.baud,
        "slave": args.slave,
        "dmm_spec": args.dmm,
        "dmm_idn": dmm_idn,
        "dmm_nplc": args.dmm_nplc,
        "max_voltage": args.max_voltage,
        "fractions": args.fractions,
        "samples_per_point": args.samples_per_point,
        "board": board_info,
        "channels": plans,
    }
    json_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    hw_rev_str = (
        f"rev {chr(ord('A') + board_info['hw_rev'])}"
        if board_info["hw_rev"] is not None else "unknown"
    )
    lines = [
        "# jw_hvb Official Instrumental Calibration Certificate",
        "",
        f"- **Timestamp (UTC)**: {payload['timestamp_utc']}",
        f"- **Operator**: `{args.operator}`",
        f"- **Board Serial**: `{args.serial}`",
        f"- **Board**: `jw_hvb` ({hw_rev_str}), Protocol `{board_info['protocol']}`, "
        f"FW `{board_info['fw_version']}` (`{board_info['fw_version_hex']}`)",
        f"- **Connection**: `{args.port}` / `{args.baud}` baud / Slave `{args.slave}`",
        f"- **Reference DMM**: `{dmm_idn}` (`{args.dmm}`, NPLC `{args.dmm_nplc:g}`)",
        f"- **Test Points**: `{[round(f * args.max_voltage) for f in args.fractions]}` V",
        "",
    ]
    svg_paths = []
    for plan in plans:
        ch = plan["ch"]
        b = plan.get("before") or {}
        vf = plan.get("step1_meas_v")
        of = plan.get("step2_out")
        ifit = plan.get("step2_i_offset")
        pc = plan.get("post_cal") or {}

        svg_file = out_dir / f"{stem}_ch{ch}.svg"
        if render_channel_svg(plan, svg_file) is not None:
            svg_paths.append(svg_file)

        lines.append(f"## Channel {ch}")
        lines.append("")
        if svg_file.exists():
            lines.append(f"![Channel {ch} Calibration Graphs]({svg_file.name})")
            lines.append("")

        if vf is not None:
            out_after = (
                f"`({of['out_k']}, {of['out_k_exp']}, {of['out_b']})`"
                if plan.get("committed_out") and of else "unchanged"
            )
            out_metric = f"max resid `{of['max_resid_v']:.3f} V`" if of else "—"
            v_after = f"`({vf['v_k']}, {vf['v_k_exp']}, {vf['v_b']})`"
            i_after = (
                f"`({b['i_k']}, {b['i_k_exp']}, {ifit['i_b']})`"
                if plan.get("committed_i_b") and ifit else "unchanged"
            )
            i_metric = (
                f"spread `{ifit['i_spread']:.0f}` raw (`{ifit['implied_b_per_point']}`)"
                if ifit else "—"
            )

            lines += [
                "| Axis | Before `(k, k_exp, b)` | After `(k, k_exp, b)` | Metric |",
                "|---|---|---|---|",
                f"| Output DAC | `({b['out_k']}, {b['out_k_exp']}, {b['out_b']})` | {out_after} | {out_metric} |",
                f"| Measured V | `({b['v_k']}, {b['v_k_exp']}, {b['v_b']})` | {v_after} | max resid `{vf['max_resid_v']:.3f} V` |",
                f"| Measured I | `({b['i_k']}, {b['i_k_exp']}, {b['i_b']})` | {i_after} | {i_metric} |",
                "",
                "### Step 1 — `meas-v` (DMM connected `HI -> TP4`, `LO -> GND1`)",
                "",
                "| Nominal (V) | DAC Code | Settled | Samples | DMM Mean (V) | Raw V Mean | Residual (V) |",
                "|---:|---:|:---:|---:|---:|---:|---:|",
            ]
            for pt in plan["step1_points"]:
                lines.append(
                    f"| {pt['nominal_v']:.1f} | {pt['dac_code']} | {'yes' if pt['settled'] else 'NO'} | "
                    f"{pt['n_samples']} | {pt['dmm_v_mean']:.3f} | {pt['raw_v_mean']:.1f} | "
                    f"{pt.get('residual_v', 0.0):+.3f} |"
                )

        if plan.get("step2_points"):
            lines += [
                "",
                "### Step 2 — Unloaded `out` + `i_cal_b` (DMM & load disconnected)",
                "",
                "| Nominal (V) | DAC Code | Settled | Samples | True Unloaded V (V) | Raw V Mean | Raw I Mean | Residual (V) |",
                "|---:|---:|:---:|---:|---:|---:|---:|---:|",
            ]
            for pt in plan["step2_points"]:
                lines.append(
                    f"| {pt['nominal_v']:.1f} | {pt['dac_code']} | {'yes' if pt['settled'] else 'NO'} | "
                    f"{pt['n_samples']} | {pt['true_unloaded_v']:.3f} | {pt['raw_v_mean']:.1f} | "
                    f"{pt['raw_i_mean']:.1f} | {pt.get('residual_v', 0.0):+.3f} |"
                )

        cv = plan.get("current_verify")
        if cv:
            lines += [
                "",
                f"### Step 3 — Current Linearity Verification (`{cv['load_ohms']/1e9:g} GOhm`, tol `±{cv['tolerance_pct']:g}%`, "
                f"overall `{'PASS' if cv['all_pass'] else 'FAIL'}`)",
                "",
                "| Target (V) | Measured V (V) | Measured I (nA) | Expected I (nA) | Error (%) | Result |",
                "|---:|---:|---:|---:|---:|:---:|",
            ]
            for pt in cv["points"]:
                lines.append(
                    f"| {pt['target_v']:.1f} | {pt['meas_v']:.1f} | {pt['meas_i_na']:.1f} | "
                    f"{pt['expected_i_na']:.1f} | {pt['err_pct']:+.2f}% | {'PASS' if pt['pass'] else 'FAIL'} |"
                )

        if pc:
            lines += [
                "",
                f"- **Post-cal Normal mode (0 V OFF)**: readback `{'OK' if pc['readback_ok'] else 'MISMATCH'}`, "
                f"status `{pc['status_hex']}` (`{'STALE' if pc['meas_stale'] else 'fresh'}`), "
                f"V = `{pc['meas_v']:+.1f} V`, I = `{pc['meas_i_na']:+.1f} nA`",
            ]
        lines.append("")

    md_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"\nSaved calibration certificate:\n  JSON: {json_path}\n  MD:   {md_path}")
    for sp in svg_paths:
        print(f"  SVG:  {sp}")
    return json_path, md_path


# ---------------------------------------------------------------------------
# CLI entry point
# ---------------------------------------------------------------------------
def build_parser():
    default_report_dir = str(pathlib.Path(__file__).resolve().parent / "reports")
    parser = argparse.ArgumentParser(
        description="jw_hvb Official 2-Step Instrumental Calibration (HDM3065-2000V-50A)."
    )
    parser.add_argument("--port", default="/dev/ttyACM2", help="Modbus RTU serial port")
    parser.add_argument("--baud", type=int, default=115200, help="Modbus baud rate")
    parser.add_argument("--slave", type=int, default=1, help="Modbus slave ID")
    parser.add_argument("--timeout", type=float, default=3.0, help="Modbus timeout (s)")
    parser.add_argument("--dmm", default="scpi://192.168.101.9:5025",
                        help="DMM backend URI: scpi://<ip>[:5025], usb, usbtmc://auto, "
                             "usbtmc:///dev/usbtmc0, serial://<port>?baud=115200, or manual")
    parser.add_argument("--dmm-timeout", type=float, default=5.0, help="DMM SCPI timeout (s)")
    parser.add_argument("--dmm-nplc", type=float, default=DEFAULT_DMM_NPLC,
                        help="DMM DCV integration NPLC (default 10)")
    parser.add_argument("--dmm-range-v", type=float, default=DEFAULT_DMM_RANGE_V,
                        help="DMM DCV range in volts (default 2000)")
    parser.add_argument("--dmm-disconnect-max-v", type=float, default=DEFAULT_DMM_DISCONNECT_MAX_V,
                        help="Max allowed DMM reading during Step 1->2 disconnect check (default 5.0 V)")
    parser.add_argument("--channels", default=None,
                        help="Comma-separated channels to calibrate (default: all)")
    parser.add_argument("--fractions", default=",".join(str(f) for f in DEFAULT_FRACTIONS),
                        help="Comma-separated fractions of max voltage")
    parser.add_argument("--samples-per-point",
                        default=",".join(str(n) for n in DEFAULT_SAMPLES_PER_POINT),
                        help="Comma-separated sample count per point")
    parser.add_argument("--max-voltage", type=float, default=JW_HVB_MAX_VOLTAGE_V,
                        help="Rated max output voltage in V (default 2000)")
    parser.add_argument("--settle-timeout-s", type=float, default=8.0)
    parser.add_argument("--settle-poll-s", type=float, default=0.3)
    parser.add_argument("--settle-tolerance-frac", type=float, default=0.001)
    parser.add_argument("--settle-tolerance-floor", type=int, default=200)
    parser.add_argument("--settle-stable-count", type=int, default=3)
    parser.add_argument("--inter-sample-s", type=float, default=0.2)
    parser.add_argument("--ramp-down-step-s", type=float, default=1.0)
    parser.add_argument("--step1-countdown-s", type=int, default=0,
                        help="Optional countdown (s) with audible beep before Step 1 energizes "
                             "and beep when Step 1 returns to 0 V OFF")
    parser.add_argument("--post-cal-settle-s", type=float, default=2.0)
    parser.add_argument("--load-suspect-fraction", type=float, default=DEFAULT_LOAD_SUSPECT_FRACTION)
    parser.add_argument("--max-residual-v", type=float, default=DEFAULT_MAX_RESIDUAL_V,
                        help="Max acceptable linear-fit residual in V (default 5.0)")
    parser.add_argument("--allow-loaded-step2-out", action="store_true",
                        help="Allow committing Step 2 out_cal even if unloaded current guard fails (unsafe on live bench)")
    parser.add_argument("--verify-current", default=None,
                        help="Optional Step 3 Normal-mode current linearity check resistance in ohms "
                             "(e.g. '1e9' or '0:1e9,1:2e9'); verify-only, never modifies i_cal_k")
    parser.add_argument("--verify-current-only", action="store_true",
                        help="Run ONLY Step 3 Normal-mode current verification (requires --verify-current, "
                             "skips DMM & Steps 1-2)")
    parser.add_argument("--verify-current-tol-pct", type=float, default=7.0,
                        help="Pass/fail tolerance (%) for --verify-current (default 7.0 for +/-5%% RI80)")
    parser.add_argument("--operator", default="unknown", help="Operator name for calibration certificate")
    parser.add_argument("--serial", default="unknown", help="Board serial/asset tag for certificate")
    parser.add_argument("--report-dir", default=default_report_dir)
    parser.add_argument("--no-report", action="store_true")
    parser.add_argument("--dry-run", action="store_true",
                        help="Verify board & DMM connectivity and print plan without energizing HV")
    parser.add_argument("-y", "--yes", action="store_true",
                        help="Skip interactive prompts (for automated tests only; unsafe on live bench)")
    return parser


def main(argv=None):
    def _sigterm_handler(_signum, _frame):
        raise KeyboardInterrupt("SIGTERM received")
    signal.signal(signal.SIGTERM, _sigterm_handler)
    parser = build_parser()
    args = parser.parse_args(argv)

    fractions = [float(f) for f in args.fractions.split(",")]
    samples = [int(n) for n in args.samples_per_point.split(",")]
    if len(fractions) != len(samples):
        print("ERROR: --fractions and --samples-per-point must have the same length")
        sys.exit(1)
    fractions, samples = zip(*sorted(zip(fractions, samples)))
    args.fractions = list(fractions)
    args.samples_per_point = list(samples)
    args.voltage_unit_exp = -3
    args.current_unit_exp = -12
    args.max_voltage_raw = round(args.max_voltage / (10.0 ** args.voltage_unit_exp))

    if args.verify_current_only and not args.verify_current:
        print("ERROR: --verify-current-only requires --verify-current (e.g. --verify-current 0:1e9,1:2e9)")
        sys.exit(1)

    dmm = None if args.verify_current_only else create_dmm(
        args.dmm, nplc=args.dmm_nplc, timeout=args.dmm_timeout
    )
    instr = connect_modbus(args.port, args.slave, args.baud, args.timeout)
    try:
        dmm_idn = "N/A (verify-current-only)"
        if dmm is not None:
            dmm_idn = dmm.idn()
            if not isinstance(dmm, ManualDmm):
                dmm.configure_dcv(range_v=args.dmm_range_v, nplc=args.dmm_nplc)
        board_info = check_board_is_jw_hvb(instr)
        args.voltage_unit_exp = board_info["voltage_unit_exp"]
        args.current_unit_exp = board_info["current_unit_exp"]
        args.max_voltage_raw = round(args.max_voltage / (10.0 ** args.voltage_unit_exp))

        channels = (
            [int(c) for c in args.channels.split(",")]
            if args.channels else list(range(board_info["supported_channels"]))
        )
        verify_map = parse_verify_current_map(args.verify_current, channels)

        hw_rev = (
            f"rev {chr(ord('A') + board_info['hw_rev'])}"
            if board_info["hw_rev"] is not None else "rev ?"
        )
        print(f"jw_hvb ({hw_rev}, proto {board_info['protocol']}, fw {board_info['fw_version']}) "
              f"Official Instrumental Calibration")
        print(f"  Board: {args.port} @ {args.baud} baud, slave {args.slave}, channels {channels}")
        print(f"  DMM:   {dmm_idn} ({args.dmm}, {args.dmm_range_v:g} V, NPLC {args.dmm_nplc:g})")
        print(f"  Points: {[round(f * args.max_voltage) for f in args.fractions]} V")

        if args.verify_current_only:
            plans = []
            for ch in channels:
                if ch not in verify_map:
                    continue
                cv = verify_current_load(
                    instr, ch, verify_map[ch], args.fractions, args.max_voltage,
                    board_info["current_unit_exp"], tol_pct=args.verify_current_tol_pct,
                    yes=args.yes, voltage_unit_exp=board_info["voltage_unit_exp"],
                )
                if cv is not None:
                    plans.append({
                        "ch": ch,
                        "before": read_channel_cal(instr, ch),
                        "step1_meas_v": None,
                        "step1_points": [],
                        "step2_out": None,
                        "step2_i_offset": None,
                        "step2_points": [],
                        "committed_meas_v": False,
                        "committed_out": False,
                        "committed_i_b": False,
                        "post_cal": None,
                        "current_verify": cv,
                        "current_unit_exp": board_info["current_unit_exp"],
                    })
            if plans and not args.no_report:
                write_reports(args.report_dir, board_info, dmm_idn, args, plans)
            print("\nDone.")
            return 0

        plans = []
        if args.dry_run:
            for ch in channels:
                calibrate_channel(instr, dmm, ch, args, dry_run=True)
            print("\nDry run complete — DMM & board verified, nothing written.")
            return 0

        unlock_calibration(instr)
        print("Calibration Mode active.")
        try:
            for ch in channels:
                plan = calibrate_channel(instr, dmm, ch, args, dry_run=False)
                if plan is not None:
                    plans.append(plan)
        finally:
            exit_calibration(instr)
            print("\nExited Calibration Mode.")

        if plans:
            verify_post_cal(
                instr, plans, board_info["current_unit_exp"], args.post_cal_settle_s,
                voltage_unit_exp=board_info["voltage_unit_exp"],
            )
            for plan in plans:
                ch = plan["ch"]
                if ch in verify_map:
                    plan["current_verify"] = verify_current_load(
                        instr, ch, verify_map[ch], args.fractions, args.max_voltage,
                        board_info["current_unit_exp"], tol_pct=args.verify_current_tol_pct,
                        yes=args.yes, voltage_unit_exp=board_info["voltage_unit_exp"],
                    )
            if not args.no_report:
                write_reports(args.report_dir, board_info, dmm_idn, args, plans)

        print("\nDone.")
        return 0
    finally:
        if dmm is not None:
            dmm.close()
        instr.serial.close()


if __name__ == "__main__":
    sys.exit(main())
