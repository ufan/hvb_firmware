# rs485-simple-adapter-cli

CLI test tool for the jw_hvb board's RS485-simple protocol adapter
(`lib/rs485_simple_adapter/` in the firmware tree) — a minimal fixed-frame
RS485 responder for a point-to-point link to an FPGA that can't implement
Modbus RTU. This tool stands in for the FPGA during bring-up/testing over a
USB-RS485 dongle.

Self-contained and portable: if you received this directory as a standalone
archive (rather than as part of the firmware repo), just extract it and
follow the usage instructions below from inside it — nothing here assumes
the rest of the repo is present. Works on Linux, macOS, and Windows (the
only runtime dependency, `pyserial`, is a pure-Python, cross-platform
package — swap `/dev/ttyACM4` for `COM3` or similar on Windows).

## Protocol

Fixed 4-byte frames, no checksum, little-endian, whole-volt units:

```
Request  (host -> board): [SOF=0xAA][REG][VAL_LO][VAL_HI]
Response (board -> host): [SOF=0x55][REG][VAL_LO][VAL_HI]
```

`REG`: `0` = CH0 target voltage (write), `1` = CH0 measured voltage (read),
`2` = CH1 target voltage (write), `3` = CH1 measured voltage (read),
`4` = persist CH0 target voltage to NVS, `5` = persist CH1 target voltage.

Target-voltage writes (REG 0/2) only take effect in RAM — they are **not**
saved across a reset until explicitly persisted via REG 4/5.

## Usage — no install needed (recommended)

With [uv](https://docs.astral.sh/uv/) installed, `cd` into this directory
and use `uv run` — it recognizes `pyproject.toml` in the current directory,
creates/reuses a project-local `.venv` automatically, and runs the command.
Nothing is installed into your system Python or any shared venv:

```bash
cd tools/rs485_simple_cli   # or wherever you extracted/cloned this directory
uv run rs485 read 0 --port /dev/ttyACM4
uv run rs485 write 1 150 --port /dev/ttyACM4
uv run rs485 persist 1 --port /dev/ttyACM4
uv run rs485 monitor --port /dev/ttyACM4 --interval 1.0
```

On Windows, use the port's `COM` name instead, e.g. `--port COM3`.

The first run creates `.venv/` next to this README (gitignored); later runs
reuse it and are near-instant. From outside this directory, `uv run --project
tools/rs485_simple_cli rs485 ...` works the same way, or use
`uvx --from tools/rs485_simple_cli rs485 ...` for a fully
ephemeral run with no local `.venv` left behind at all.

## Install (alternative)

If you'd rather install it properly (e.g. into a project venv):

```bash
pip install -e .
# or, for running the test suite too:
pip install -e ".[dev]"
```

## Usage

```bash
# Read CH0's measured voltage
rs485 read 0 --port /dev/ttyACM4

# Set CH1's target voltage to 150 V — drives real HV output, confirm the
# board's output is safely terminated/isolated before doing this
rs485 write 1 150 --port /dev/ttyACM4

# Persist CH1's current target voltage to NVS so it survives a reset —
# writes above are RAM-only until you do this
rs485 persist 1 --port /dev/ttyACM4

# Continuously poll both channels' measured voltage once a second
rs485 monitor --port /dev/ttyACM4 --interval 1.0

# Add -v/--verbose to any command to print the raw request/response frames
rs485 read 0 --port /dev/ttyACM4 -v
```

(Drop the `uvx --from tools/rs485_simple_cli` prefix above if you installed
it instead — the command name is the same either way.)

Common options (all subcommands): `--port` (required), `--baud` (default
115200), `--timeout` (per-attempt read timeout, default 0.5s), `--retries`
(default 3 — the board silently drops malformed frames, so the client
retries rather than the board sending an error response).

## Tests

Pure protocol logic (`protocol.py`) has no hardware dependency:

```bash
# no install needed, from inside this directory:
cd tools/rs485_simple_cli   # or wherever you extracted/cloned this directory
uv run --extra dev pytest tests

# or, if installed with the [dev] extra:
pytest tools/rs485_simple_cli/tests
```
