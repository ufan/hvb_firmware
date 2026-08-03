"""Command-line entry point for testing the jw_hvb RS485-simple adapter."""

from __future__ import annotations

import argparse
import sys
import time
from typing import List, Optional

from . import protocol
from .transport import Rs485SimpleTransport, Rs485SimpleTransportError


def _add_common_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--port", required=True, help="serial port, e.g. /dev/ttyACM4")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=0.5,
			help="per-attempt read timeout, in seconds")
    parser.add_argument("--retries", type=int, default=3)
    parser.add_argument("-v", "--verbose", action="store_true",
			help="print raw request/response frames")


def _print_frame(direction: str, frame: bytes, verbose: bool) -> None:
    if verbose:
        print(f"{direction} {frame.hex(' ')}", file=sys.stderr)


def cmd_read(args: argparse.Namespace) -> int:
    reg = protocol.measured_reg(args.channel)
    request = protocol.build_request(reg)
    with Rs485SimpleTransport(args.port, args.baud, args.timeout, args.retries) as t:
        _print_frame("->", request, args.verbose)
        response = t.exchange(request, expected_reg=reg)
    print(f"CH{args.channel} measured voltage: {response.volts} V")
    return 0


def cmd_write(args: argparse.Namespace) -> int:
    reg = protocol.target_reg(args.channel)
    request = protocol.build_request(reg, args.volts)
    with Rs485SimpleTransport(args.port, args.baud, args.timeout, args.retries) as t:
        _print_frame("->", request, args.verbose)
        response = t.exchange(request, expected_reg=reg)
    print(f"CH{args.channel} target voltage set, board reports: {response.volts} V")
    return 0


def cmd_persist(args: argparse.Namespace) -> int:
    reg = protocol.persist_reg(args.channel)
    request = protocol.build_request(reg)
    with Rs485SimpleTransport(args.port, args.baud, args.timeout, args.retries) as t:
        _print_frame("->", request, args.verbose)
        response = t.exchange(request, expected_reg=reg)
    print(f"CH{args.channel} target voltage persisted to NVS: {response.volts} V")
    return 0


def cmd_monitor(args: argparse.Namespace) -> int:
    channels = range(protocol.CHANNEL_COUNT) if args.channel is None else [args.channel]
    with Rs485SimpleTransport(args.port, args.baud, args.timeout, args.retries) as t:
        try:
            while True:
                readings = []
                for ch in channels:
                    reg = protocol.measured_reg(ch)
                    request = protocol.build_request(reg)
                    _print_frame("->", request, args.verbose)
                    response = t.exchange(request, expected_reg=reg)
                    readings.append(f"CH{ch}={response.volts}V")
                print("  ".join(readings))
                time.sleep(args.interval)
        except KeyboardInterrupt:
            pass
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="rs485",
        description="Test CLI for the jw_hvb RS485-simple protocol adapter "
                    "(fixed 4-byte frames, whole-volt units).",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    read_parser = subparsers.add_parser("read", help="read a channel's measured voltage")
    read_parser.add_argument("channel", type=int, choices=range(protocol.CHANNEL_COUNT))
    _add_common_args(read_parser)
    read_parser.set_defaults(func=cmd_read)

    write_parser = subparsers.add_parser("write", help="set a channel's target voltage")
    write_parser.add_argument("channel", type=int, choices=range(protocol.CHANNEL_COUNT))
    write_parser.add_argument("volts", type=int, help="target voltage, whole volts")
    _add_common_args(write_parser)
    write_parser.set_defaults(func=cmd_write)

    persist_parser = subparsers.add_parser(
        "persist", help="persist a channel's current target voltage to NVS (survives a reset)")
    persist_parser.add_argument("channel", type=int, choices=range(protocol.CHANNEL_COUNT))
    _add_common_args(persist_parser)
    persist_parser.set_defaults(func=cmd_persist)

    monitor_parser = subparsers.add_parser("monitor", help="repeatedly read measured voltage")
    monitor_parser.add_argument("--channel", type=int, choices=range(protocol.CHANNEL_COUNT),
				default=None, help="single channel to monitor (default: both)")
    monitor_parser.add_argument("--interval", type=float, default=1.0,
				help="seconds between reads")
    _add_common_args(monitor_parser)
    monitor_parser.set_defaults(func=cmd_monitor)

    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (Rs485SimpleTransportError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
