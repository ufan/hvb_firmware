# RS485-Simple Adapter Guide — for FPGA-side integration

This is the wire-protocol and integration reference for the **RS485-simple
adapter**: a minimal, fixed-frame alternative to the board's normal Modbus
RTU interface, built specifically for an FPGA master that cannot implement a
protocol stack as complex as Modbus RTU. It's written for the person
designing the FPGA-side logic — no familiarity with this repo's firmware
source is assumed.

*(中文版本: [rs485-simple-adapter-guide.zh.md](rs485-simple-adapter-guide.zh.md))*

**Status: prototype.** This adapter exists for one specific integration and
may not be maintained long-term. If register content or frame layout ever
needs to change, that will be a new, explicitly-versioned revision of this
document — there is no in-band version/capability negotiation in the
protocol itself (see [§7](#7-known-limitations--non-goals)).

Firmware source: `lib/rs485_simple_adapter/` (single file,
`rs485_simple_adapter.c`). Related docs:
[`modbus-reference.md`](modbus-reference.md) (the interface this replaces —
useful for background, not needed to use this one),
[`operating-mode-guide.md`](operating-mode-guide.md) (what "Automatic mode"
means and why it matters here),
[`flashing-and-debug-guide.md`](flashing-and-debug-guide.md) (general
flashing/debug background beyond §5 below).

---

## 1. Rationale

The board's standard interface is Modbus RTU (`lib/modbus_adapter/`) — CRC16
framing, function codes, a 40-register-per-channel address map, T3.5
silence-based frame delimiting. That's the right choice for a general-purpose
host tool, but it is a lot of protocol stack for an FPGA to implement in HDL:
CRC16 computation, variable-length ADU parsing, and timing-based (not
length-based) frame boundary detection are all real logic-and-verification
cost that isn't justified for this integration.

This integration's board is wired **point-to-point** to one FPGA on a
dedicated RS485 port — there's no multidrop bus to address, no other
protocol adapter to coexist with, and only two values the FPGA actually
needs per channel: a target voltage to set, and a measured voltage to read
back. Given that, the simplest correct design is:

- **Fixed-length frames** (no length field, no escaping, no CRC) — an FPGA
  can parse this as a plain shift-register-and-counter, no state machine
  needed beyond "count 4 bytes after a marker byte."
- **A small, fixed set of registers, addressed by a 1-byte selector** (see
  [§4.1](#41-register-map)) — no address-space/offset table to implement.
- **The board is always the responder, never the initiator** — the FPGA
  drives every transaction; the board never sends unsolicited data.

This is a deliberate trade against Modbus's generality: no checksum, no
error/status codes, no multidrop addressing, no capability negotiation. Those
are all real gaps for anything beyond this specific point-to-point prototype
integration — see [§7](#7-known-limitations--non-goals).

---

## 2. Physical / transport layer

| | |
|---|---|
| Physical layer | RS-485, half-duplex, single twisted pair |
| Transceiver | MAX3485 |
| Baud rate | **115200**, fixed (not runtime-configurable, unlike Modbus) |
| Serial format | 8N1 (8 data bits, no parity, 1 stop bit) |
| Direction control | Board-side only — its own DE/RE pins are tied together and driven by firmware. The FPGA side must implement its own transceiver direction control; the board does not coordinate that for you. |
| Addressing | None — point-to-point link, no slave address byte on the wire |

The board is a **passive responder**: it never transmits except in direct
reply to a request frame. The FPGA is the bus master and must drive all
timing, including handling its own transceiver's TX/RX turnaround.

**Turnaround budget**: after the board finishes receiving a 4-byte request,
it may take on the order of tens to a couple hundred milliseconds to reply,
depending on which register is addressed (writes go through an internal
command queue; reads are faster). Design your polling loop with a timeout of
at least **250 ms** before considering a request lost, and retry — see
[§4](#4-expected-behavior) for why silent timeouts are the normal error path,
not an edge case.

---

## 3. Frame structure

Both directions use the same fixed 4-byte shape — no length field, no
escaping, no checksum:

```
Request  (FPGA  -> board): [0]=SOF(0xAA) [1]=REG [2]=VAL_LO [3]=VAL_HI
Response (board -> FPGA):  [0]=SOF(0x55) [1]=REG [2]=VAL_LO [3]=VAL_HI
```

- **Byte 0 — SOF (start of frame)**: `0xAA` for a request, `0x55` for a
  response. Two different values, not a shared marker — this lets a
  receiver resynchronize after a dropped/corrupted byte (scan for the byte
  you expect next), and lets either side reject a frame that's obviously the
  wrong direction (e.g. an echoed transmission on a misbehaving transceiver).
- **Byte 1 — REG**: a 1-byte register selector, `0`–`5` (see
  [§4](#4-expected-behavior)'s table). Any other value is rejected.
- **Bytes 2–3 — VAL**: a **signed 16-bit integer, little-endian**
  (`VAL_LO` is the low byte, `VAL_HI` is the high byte — i.e. `value =
  VAL_LO | (VAL_HI << 8)`, then interpret as two's-complement).

  **This is the opposite byte order from Modbus**, which is big-endian.
  Double-check your HDL/decoding logic against this explicitly if you have
  Modbus experience on this board family already — it is an easy place to
  get bitten by an assumption carried over from the other interface.

- **No checksum, no CRC.** This was a deliberate simplicity/robustness
  trade-off for this point-to-point prototype link — see
  [§7](#7-known-limitations--non-goals).

### Worked example

Request: set channel 0's target voltage to 150 V.

```
AA 00 96 00
```
- `AA` — request SOF
- `00` — REG 0 (channel 0 target voltage, write)
- `96 00` — 150 decimal = `0x0096`, little-endian → low byte `0x96`, high byte `0x00`

Expected response (board echoes the *stored* value, see §4):

```
55 00 96 00
```

Request: persist channel 0's current target voltage to NVS (see
[§4.7](#47-persisting-the-target-voltage)) — `VAL` is ignored:

```
AA 04 00 00
```

Expected response, echoing the value that was actually saved:

```
55 04 96 00
```

---

## 4. Expected behavior

### 4.1 Register map

Six registers exist in total, selected by the REG byte. There is no other
addressable state in this protocol — no status/fault bits, no version
register, no general-purpose configuration registers.

| REG | Channel | Direction | Meaning |
|---|---|---|---|
| `0` | CH0 | Write | Set CH0 target voltage |
| `1` | CH0 | Read | Read CH0 measured voltage |
| `2` | CH1 | Write | Set CH1 target voltage |
| `3` | CH1 | Read | Read CH1 measured voltage |
| `4` | CH0 | Write (command) | Persist CH0's current target voltage to NVS — see [§4.7](#47-persisting-the-target-voltage) |
| `5` | CH1 | Write (command) | Persist CH1's current target voltage to NVS — see [§4.7](#47-persisting-the-target-voltage) |

For REG 0–3, `channel = REG >> 1`, `is_write = (REG & 1) == 0` — the two
bits pack cleanly if you'd rather decode it that way in HDL than with a
lookup table. REG 4/5 don't extend that bit packing (they're `channel + 4`,
not a third op-code bit) — this was a deliberate choice to keep REG 0–3's
existing decode logic completely untouched when this pair was added, at the
cost of a slightly less uniform encoding. If your decoder already handles
0–3 via the shift/mask above, treat 4/5 as two extra explicit-value cases
rather than trying to fold them into the same bit math.

### 4.2 Units

**`VAL` is whole volts**, signed 16-bit, both directions. Internally the
board represents voltage at 0.1 V/LSB and the adapter converts at the
boundary (round-to-nearest on reads; a plain ×10 on writes, which is always
exact since the input is already a whole number) — you never need to handle
that internal scale. Range in practice: this board's rated output is up to
~2000 V, well within `int16`'s ±32767 range.

### 4.3 Write semantics — the response is not an echo

For a write request (REG 0 or 2), the board:

1. Converts `VAL` to its internal representation and applies it as the
   channel's target voltage.
2. Reads back **the value actually stored** (which may differ from what you
   requested if the board clamps it — e.g. against its configured maximum
   target voltage) and returns *that* in the response's `VAL` field.

**Always check the response value, don't assume it matches your request.**
The response tells you what the board actually did, which is the
authoritative answer to "what is this channel's target voltage right now."

For a read request (REG 1 or 3), the request's own `VAL` bytes are ignored
by the board (send `00 00`, or anything — it doesn't matter) and the
response carries the current measured voltage.

### 4.4 Operating mode and current protection — forced automatically, not FPGA-visible

At boot, before the RS485 link even comes up, the adapter forces two things
on the board that are **not exposed as protocol registers** — you cannot
read or change them over this link, and you don't need to:

- **Automatic operating mode.** In this mode, writing a non-zero target
  voltage to a channel automatically enables that channel's output — there
  is no separate "enable output" register or command in this protocol. A
  target of `0` disables the channel's output; any non-zero target enables
  it (assuming the channel has no active fault). This is the single most
  important behavioral fact to design your FPGA control logic around: **the
  target-voltage write is also the output on/off control.**
- **Current protection disabled**, on both channels. The board will not
  trip/fault on overcurrent while running this adapter. This was an explicit
  requirement for this integration, not a firmware default — do not assume
  any current-based safety net exists on this interface.

### 4.5 Error handling — silent drop, client retries

There is no error/status/NACK response of any kind. If a request is
malformed (bad SOF, unrecognized REG byte) or an internal operation fails,
**the board simply does not respond** — it does not send anything back at
all. From the FPGA's perspective this is indistinguishable from "the request
was lost in transit."

**Design implication: your polling loop must have a timeout and a retry.**
There is no other way to detect a dropped/rejected request. A read/write
that gets no response within your timeout budget (see
[§2](#2-physical--transport-layer)) should simply be retried. This is
normal, expected operation, not a rare failure path — design for it from the
start rather than treating timeouts as exceptional.

### 4.6 Mutual exclusivity with Modbus

A given firmware build runs either the Modbus adapter or this one, never
both — they share the same physical UART and DE-GPIO, and Zephyr's Modbus
subsystem takes exclusive ownership of that UART's interrupt callback. If
you ever see a board not responding to this protocol at all (not even
intermittently), the first thing to check is which firmware image is
actually flashed — see [§5](#5-build-and-flash).

### 4.7 Persisting the target voltage

A write to REG 0/2 only updates the channel's target voltage in **RAM**. It
is not written to flash/NVS by that write alone — persisting it is a
separate, explicit step: send REG 4 (CH0) or REG 5 (CH1). `VAL` is ignored
on the request; the response echoes back the value that was actually saved,
same shape as a target-voltage write response (see the worked example in
[§3](#3-frame-structure)).

**If you never send REG 4/5, the target voltage does not survive a board
reset or power-cycle.** Concretely: if the board loses power or is reset
without ever having been persisted, the channel comes back up driving
whatever was last *explicitly saved* — not whatever the FPGA most recently
commanded via REG 0/2. On a board that's never had anything persisted
through this interface, that means whatever was last saved via
Modbus/shell-based calibration work, or nothing at all on a never-calibrated
board.

**Design implication:** decide deliberately whether your use case wants
persistence. Two reasonable designs:

- **Never persist** — re-send the desired target voltage explicitly every
  time the link (re)establishes (e.g. on every reconnect, or on a fixed
  post-boot delay), and never send REG 4/5 at all. Simplest, and avoids any
  flash-wear concern from persisting on every control-loop update.
- **Persist deliberately, not on every write** — send REG 4/5 only after a
  target voltage has settled somewhere you want it to survive a reset (e.g.
  after a calibration/commissioning step, not as part of a fast control
  loop). Flash/NVS wear is the reason not to persist on every REG 0/2 write:
  treat REG 4/5 as an occasional "commit" action, not a routine part of
  every write.

---

## 5. Build and flash

The RS485-simple adapter is a **build-time choice**, selected by an extra
Kconfig fragment layered on top of the board's normal application build.

### Build

```bash
west build -b jw_hvb applications/psb_controller -- -DEXTRA_CONF_FILE=rs485_simple.conf
```

(`rs485_simple.conf` lives at
`applications/psb_controller/rs485_simple.conf` and disables the Modbus
adapter while enabling this one — you don't need to edit it.)

For `jw_lvb` or other board variants, substitute `-b <board>` — the
Kconfig fragment itself is board-agnostic (it just selects which UI adapter
gets built), though whether it's meaningful depends on that board having the
same two-channel HV topology this protocol assumes.

### Flash

```bash
tools/factory/01_flash/flash.sh --board jw_hvb --build-dir <your-build-dir>
```

This is a plain `west flash` under the hood — see
[`flashing-and-debug-guide.md`](flashing-and-debug-guide.md) for probe setup
(J-Link is the default runner) if you haven't flashed this board before.
Flashing this build does **not** erase the board's calibration data — that
lives in a separate NVS flash partition outside the application's own code
region, so switching between the Modbus build and this one (in either
direction) preserves calibration. Just don't add a full chip-erase step to
your flashing routine, which would defeat that isolation.

To go back to the standard Modbus build, rebuild/reflash without the extra
conf file (plain `west build -b jw_hvb applications/psb_controller`).

---

## 6. Tool usage — CLI test tool

`tools/rs485_simple_cli/` is a small Python CLI that speaks this exact
protocol, useful for standing in for the FPGA during bring-up (bench-testing
the board before your FPGA logic is ready, or cross-checking your FPGA
implementation's frames against a known-good reference).

**No install needed** — with [uv](https://docs.astral.sh/uv/) on your
machine, `cd` into the tool directory and run it directly:

```bash
cd tools/rs485_simple_cli

# Read CH0's measured voltage
uv run rs485 read 0 --port /dev/ttyACM4

# Set CH1's target voltage to 150 V — this drives real HV output; confirm
# the board's output is safely terminated/isolated before doing this
uv run rs485 write 1 150 --port /dev/ttyACM4

# Persist CH1's current target voltage to NVS so it survives a reset (see
# §4.7) — writes above are RAM-only until you do this
uv run rs485 persist 1 --port /dev/ttyACM4

# Continuously poll both channels' measured voltage once a second
uv run rs485 monitor --port /dev/ttyACM4 --interval 1.0

# Add -v to any command to print the raw request/response frame bytes —
# useful for directly comparing against what your FPGA's logic analyzer
# capture shows
uv run rs485 read 0 --port /dev/ttyACM4 -v
```

`--port` is your board's serial device (a USB-RS485 adapter on your bench,
not the FPGA — this tool substitutes for the FPGA, it doesn't talk to it).
Other options: `--baud` (default 115200, matches §2), `--timeout` (default
0.5s per attempt), `--retries` (default 3).

Full usage and alternative install methods (`uvx`, `pip install`):
[`tools/rs485_simple_cli/README.md`](../../tools/rs485_simple_cli/README.md).

---

## 7. Known limitations / non-goals

Worth stating explicitly, since none of these are things a Modbus-experienced
integrator would expect to be missing:

- **No checksum.** A corrupted frame that happens to have a valid SOF byte
  and a valid REG value (0–5) will be accepted and acted on. This was an
  explicit simplicity trade-off for this short, point-to-point prototype
  link — not an oversight. If link integrity becomes a concern (longer
  cable runs, noisier environment), that would need to be a follow-up
  revision of this protocol, not something to route around at the FPGA
  level.
- **No addressing.** This only works point-to-point. It cannot be extended
  to a multidrop bus with multiple boards without a protocol revision.
- **No status/fault/version registers.** If the board is faulted, in the
  wrong mode, or running the wrong firmware entirely, this protocol gives
  you no way to detect that — you'll just see writes silently not take
  effect or reads return values that don't make sense. There is no
  self-diagnostic surface here.
- **Not a long-term-supported interface.** This adapter was built for one
  specific integration. If requirements change further (checksums,
  addressing, new data beyond target/measured voltage), expect a new
  document and possibly a new REG numbering — don't design FPGA logic that
  assumes today's REG 0–5 map is permanently fixed and extensible in place.
  (REG 4/5 themselves are one such extension, added after the initial
  0–3-only version of this protocol.)
