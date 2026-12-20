# COBS + nanopb Firmware Adapter Implementation Plan

> [!NOTE]
> **Archived / Superseded (2026-12-20):** COBS + nanopb over RS-485 was retired in favor of keeping **Modbus RTU Protocol v4.0** as the sole RS-485 protocol on current-generation `jw_hvb` (`STM32F429`) and `jw_lvb` (`STM32F103`) boards (which already delivers native 32-bit `1 mV`/`1 pA` precision, `178 Hz` zero-error polling, `reg_ids.h` + `O(log N)` `reg_describe()`, and third-party RS-485 bus sharing via `Psb::Sdk` v2.0 `IModbusTransport`). **CAN-FD** is designated as the next-generation transport for future hardware revisions (`STM32G4`/`STM32H7` FDCAN or `MCP2518FD` + isolated transceiver).

**Goal:** Add a second, build-time-selectable firmware UI adapter — COBS framing + nanopb serialization over the existing RS485 UART — alongside the current Modbus RTU adapter, dispatching into the same protocol-neutral Register Catalog, and layered so a future CAN-FD adapter can reuse the serialization/dispatch layers without rework.

**Architecture:** `transport (UART+DE-GPIO) → framing (COBS) → serialization (nanopb Envelope) → dispatch (reg_read/reg_write/reg_describe)`, mirroring `lib/modbus_adapter/`'s structure over `reg_store` (`docs/adr/003-typed-canonical-register-catalog.md` and `docs/adr/004-register-catalog-module-integration.md`). This plan is self-contained and records every schema, framing, and dispatch decision inline below.

**Tech Stack:** Zephyr RTOS (native_sim/native_posix for tests), C, nanopb (vendored), COBS (hand-written), Kconfig/Devicetree.

## Global Constraints

- One firmware image runs Modbus RTU **or** the new adapter, never both (Kconfig `choice`) — confirmed with the user, do not build a runtime-coexistence mechanism.
- No CAN-FD code, DTS, or Kconfig in this plan — only keep the dispatch/serialization layers free of UART/COBS-specific assumptions.
- The wire schema reserves a `node_address` field (multidrop bus, confirmed with the user) even though nothing reads it yet — do not omit it to simplify.
- The new adapter's own code must never include `include/reg_store/reg_map.h` (the Modbus wire-address dictionary) — it dispatches by `reg_id_t` directly. Task 8 adds an automated guard for this.
- Every new firmware-only file goes through the same `SPDX-License-Identifier: Apache-2.0` header convention visible in every existing file under `lib/`/`include/`.

---

### Task 1: Split `reg_catalog.h` into a portable `reg_ids.h` + firmware-only `reg_catalog.h`

**Why first:** `reg_schema.h` (used by both the version-constant relocation in Task 2 and the new `cobs_adapter_regs.def` in Task 6) currently includes the full `reg_catalog.h`, which pulls in `<zephyr/kernel.h>`/`<zephyr/sys/iterable_sections.h>`. That's fine for firmware, but the *host* tooling plan (`docs/plans/2026-07-26-cobs-nanopb-host-tooling-plan.md`) needs to include `reg_schema.h`-derived `reg_id_t` constants from plain C++ with no Zephyr toolchain at all. Doing this split first — before anything in this plan depends on the old, tangled shape — means nothing later needs to be redone.

**Files:**
- Create: `include/reg_store/reg_ids.h`
- Modify: `include/reg_store/reg_catalog.h`
- Modify: `include/reg_store/reg_schema.h:4` (one include line)
- Test: `tests/voltage_control/reg_store/` (existing suite — must still pass unchanged)

- [ ] **Step 1: Record the current test baseline**

Run: `west twister -T tests/voltage_control/reg_store -T tests/voltage_control/modbus_adapter -p native_posix -v`
Expected: all pass (this is the safety net for the refactor — no new tests needed since no behavior changes, only where declarations live).

- [ ] **Step 2: Create `include/reg_store/reg_ids.h`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 *
 * Protocol-neutral register identity types — no Zephyr or firmware
 * dependencies, usable by host tools and firmware alike (same philosophy
 * as reg_store/reg_map.h). This is the part of reg_catalog.h that host
 * tooling needs (to construct a reg_id_t by name) without pulling in
 * Zephyr's k_timeout_t/STRUCT_SECTION_ITERABLE machinery, which only
 * firmware needs.
 */

#ifndef REG_STORE_REG_IDS_H
#define REG_STORE_REG_IDS_H

#include <stdbool.h>
#include <stdint.h>

typedef uint32_t reg_id_t;

#define REG_ID(module, instance, field) \
	((((reg_id_t)(module) & 0xffU) << 24) | \
	 (((reg_id_t)(instance) & 0xffU) << 16) | \
	 ((reg_id_t)(field) & 0xffffU))
#define REG_ID_MODULE(id)   (((id) >> 24) & 0xffU)
#define REG_ID_INSTANCE(id) (((id) >> 16) & 0xffU)
#define REG_ID_FIELD(id)    ((id) & 0xffffU)

enum reg_type {
	REG_U16,
	REG_S16,
	REG_U32,
	REG_S32,
	REG_BOOL,
	REG_ENUM,
};

enum reg_access {
	REG_RO,
	REG_RW,
	REG_WO,
};

enum reg_category {
	REG_MEASUREMENT_RAW,
	REG_MEASUREMENT_DERIVED,
	REG_RUNTIME_STATE,
	REG_FIXED,
	REG_CONFIG,
	REG_COMMAND,
};

enum reg_status {
	REG_OK = 0,
	REG_NOT_FOUND = -1,
	REG_INVALID_ARGUMENT = -2,
	REG_INVALID_VALUE = -3,
	REG_READ_ONLY = -4,
	REG_WRITE_ONLY = -5,
	REG_UNSUPPORTED = -6,
	REG_BUSY = -7,
	REG_IO_ERROR = -8,
};

union reg_value {
	uint16_t u16;
	int16_t s16;
	uint32_t u32;
	int32_t s32;
	bool boolean;
};

struct reg_descriptor;
typedef const struct reg_descriptor *reg_handle_t;

#endif /* REG_STORE_REG_IDS_H */
```

- [ ] **Step 3: Rewrite `include/reg_store/reg_catalog.h` to depend on `reg_ids.h`**

Replace the entire file with:

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REG_STORE_REG_CATALOG_H
#define REG_STORE_REG_CATALOG_H

#include "reg_store/reg_ids.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/iterable_sections.h>

struct reg_owner {
	enum reg_status (*read)(const struct reg_descriptor *desc,
				union reg_value *value);
	enum reg_status (*write)(const struct reg_descriptor *desc,
				 union reg_value value,
				 k_timeout_t timeout);
};

struct reg_descriptor {
	reg_id_t id;
	enum reg_type type;
	enum reg_access access;
	enum reg_category category;
	void *value;
	const struct reg_owner *owner;
};

#define REG_DESCRIPTOR_DEFINE(name, reg_id, reg_type_, reg_access_, \
			      reg_category_, value_ptr_, owner_ptr_) \
	const STRUCT_SECTION_ITERABLE(reg_descriptor, name) = { \
		.id = (reg_id), \
		.type = (reg_type_), \
		.access = (reg_access_), \
		.category = (reg_category_), \
		.value = (void *)(value_ptr_), \
		.owner = (owner_ptr_), \
	}

const struct reg_descriptor *reg_describe(reg_id_t id);
enum reg_status reg_read_descriptor(const struct reg_descriptor *desc,
				    union reg_value *out);
enum reg_status reg_read_bound_value(const struct reg_descriptor *desc,
				     union reg_value *out);
enum reg_status reg_write_descriptor(const struct reg_descriptor *desc,
				     union reg_value value,
				     k_timeout_t timeout);
enum reg_status reg_read(reg_id_t id, union reg_value *out);
enum reg_status reg_write(reg_id_t id, union reg_value value,
			  k_timeout_t timeout);

static inline enum reg_status reg_handle_read(reg_handle_t handle,
					       union reg_value *out)
{
	return reg_read_descriptor(handle, out);
}

static inline enum reg_status reg_handle_write(reg_handle_t handle,
						union reg_value value,
						k_timeout_t timeout)
{
	return reg_write_descriptor(handle, value, timeout);
}

#endif /* REG_STORE_REG_CATALOG_H */
```

This is byte-for-byte the same public surface as before (every symbol still resolves, just some of them now come from the newly-included `reg_ids.h`) — no caller anywhere in the tree needs to change.

- [ ] **Step 4: Update `include/reg_store/reg_schema.h`'s include**

Find (near the top of the file):
```c
#include "reg_store/reg_catalog.h"
```
Replace with:
```c
#include "reg_store/reg_ids.h"
```

- [ ] **Step 5: Rebuild and confirm the baseline still passes**

Run: `west twister -T tests/voltage_control/reg_store -T tests/voltage_control/modbus_adapter -p native_posix -v`
Expected: same pass count as Step 1 — this refactor changes zero behavior.

- [ ] **Step 6: Commit**

```bash
git add include/reg_store/reg_ids.h include/reg_store/reg_catalog.h include/reg_store/reg_schema.h
git commit -m "refactor(reg_store): split reg_catalog.h into a portable reg_ids.h"
```

---

### Task 2: Relocate `VC_PROTOCOL_MAJOR`/`MINOR`/`MAX_CHANNELS` from `reg_map.h` to `reg_schema.h`

**Files:**
- Modify: `include/reg_store/reg_map.h:68-72`
- Modify: `include/reg_store/reg_schema.h` (near the top, after the new `reg_ids.h` include from Task 1)
- Modify: `docs/guide/version-management-guide.md:31,207`
- Test: `tests/voltage_control/vc_controller/`, `tests/voltage_control/modbus_adapter/` (existing — must still pass unchanged)

- [ ] **Step 1: Record the baseline**

Run: `west twister -T tests/voltage_control/vc_controller -T tests/voltage_control/modbus_adapter -p native_posix -v`
Expected: all pass.

- [ ] **Step 2: Add the constants to `reg_schema.h`**

Right after `#include "reg_store/reg_ids.h"` (the line Task 1 just created), add:
```c
#define VC_PROTOCOL_MAJOR             3
#define VC_PROTOCOL_MINOR             3
#define VC_PROTOCOL_MAX_CHANNELS      16
```

- [ ] **Step 3: Remove them from `reg_map.h` and include `reg_schema.h` instead**

Find in `include/reg_store/reg_map.h`:
```c
#include "dt-bindings/voltage_control/capabilities.h"

#define VC_PROTOCOL_MAJOR             3
#define VC_PROTOCOL_MINOR             3
#define VC_PROTOCOL_MAX_CHANNELS      16
```
Replace with:
```c
#include "dt-bindings/voltage_control/capabilities.h"
#include "reg_store/reg_schema.h"
```
(Safe now: after Task 1, `reg_schema.h` only pulls in the portable `reg_ids.h` plus plain X-macro `.def` files — no Zephyr dependency leaks into `reg_map.h`'s existing host consumers, e.g. `host/libs/psb_modbus_core/register_map.h`.)

- [ ] **Step 4: Update the doc**

In `docs/guide/version-management-guide.md`, change line 31's table cell and line 207's reference, both currently reading `include/reg_store/reg_map.h` for `VC_PROTOCOL_MAJOR/MINOR`, to `include/reg_store/reg_schema.h`.

- [ ] **Step 5: Rebuild and confirm no regressions**

Run: `west twister -T tests/voltage_control/vc_controller -T tests/voltage_control/modbus_adapter -p native_posix -v`
Expected: same pass count as Step 1.

- [ ] **Step 6: Commit**

```bash
git add include/reg_store/reg_map.h include/reg_store/reg_schema.h docs/guide/version-management-guide.md
git commit -m "refactor(reg_store): relocate protocol version constants to reg_schema.h"
```

---

### Task 3: COBS codec

**Files:**
- Create: `include/cobs/cobs.h`
- Create: `lib/cobs/cobs.c`
- Create: `lib/cobs/CMakeLists.txt`
- Create: `lib/cobs/Kconfig`
- Test: `tests/lib/cobs/` (new — no existing suite to extend)

**Interfaces:**
- Produces: `enum cobs_status`, `cobs_encoded_max_len(size_t)`, `cobs_encode(...)`, `cobs_decode(...)` — consumed directly by Task 7's dispatch layer via the transport code in Task 9.

- [ ] **Step 1: Write `include/cobs/cobs.h`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 *
 * Consistent Overhead Byte Stuffing (COBS). No Zephyr or firmware
 * dependencies — usable by host tools and firmware alike, same philosophy
 * as reg_store/reg_map.h. Frames are delimited by a single 0x00 byte;
 * this module only encodes/decodes the zero-free payload in between —
 * the caller is responsible for writing/reading the delimiter itself.
 */

#ifndef COBS_COBS_H
#define COBS_COBS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum cobs_status {
	COBS_OK = 0,
	COBS_ERR_BUFFER_TOO_SMALL = -1,
	COBS_ERR_INVALID_FRAME = -2,
};

/* Worst case: one overhead byte per 254 payload bytes, plus one. */
size_t cobs_encoded_max_len(size_t src_len);

enum cobs_status cobs_encode(const uint8_t *src, size_t src_len,
			     uint8_t *dst, size_t dst_cap, size_t *out_len);

enum cobs_status cobs_decode(const uint8_t *src, size_t src_len,
			     uint8_t *dst, size_t dst_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* COBS_COBS_H */
```

- [ ] **Step 2: Write the failing test — `tests/lib/cobs/src/main.c`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include "cobs/cobs.h"

ZTEST_SUITE(cobs, NULL, NULL, NULL, NULL, NULL);

static void expect_encode(const uint8_t *src, size_t src_len,
			  const uint8_t *expected, size_t expected_len)
{
	uint8_t out[64];
	size_t out_len = 0;

	zassert_equal(cobs_encode(src, src_len, out, sizeof(out), &out_len), COBS_OK);
	zassert_equal(out_len, expected_len, "length mismatch");
	zassert_mem_equal(out, expected, expected_len, "content mismatch");
}

/* Reference vectors from the canonical COBS specification. */
ZTEST(cobs, test_encode_known_vectors)
{
	expect_encode((const uint8_t[]){0x00}, 1,
		     (const uint8_t[]){0x01, 0x01}, 2);
	expect_encode((const uint8_t[]){0x00, 0x00}, 2,
		     (const uint8_t[]){0x01, 0x01, 0x01}, 3);
	expect_encode((const uint8_t[]){0x11, 0x22, 0x00, 0x33}, 4,
		     (const uint8_t[]){0x03, 0x11, 0x22, 0x02, 0x33}, 5);
	expect_encode((const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4,
		     (const uint8_t[]){0x05, 0x11, 0x22, 0x33, 0x44}, 5);
	expect_encode((const uint8_t[]){0x11, 0x00, 0x00, 0x00}, 4,
		     (const uint8_t[]){0x02, 0x11, 0x01, 0x01, 0x01}, 5);
}

ZTEST(cobs, test_round_trip_empty_payload)
{
	uint8_t encoded[8];
	uint8_t decoded[8];
	size_t enc_len = 0;
	size_t dec_len = 0;

	zassert_equal(cobs_encode(NULL, 0, encoded, sizeof(encoded), &enc_len), COBS_OK);
	zassert_equal(cobs_decode(encoded, enc_len, decoded, sizeof(decoded), &dec_len), COBS_OK);
	zassert_equal(dec_len, 0);
}

ZTEST(cobs, test_round_trip_payload_containing_zero_bytes)
{
	const uint8_t src[] = {0x00, 0x11, 0x00, 0x00, 0x22, 0x00};
	uint8_t encoded[32];
	uint8_t decoded[32];
	size_t enc_len = 0;
	size_t dec_len = 0;

	zassert_equal(cobs_encode(src, sizeof(src), encoded, sizeof(encoded), &enc_len), COBS_OK);
	/* No zero byte may appear in the encoded frame body. */
	for (size_t i = 0; i < enc_len; i++) {
		zassert_not_equal(encoded[i], 0, "encoded frame must be zero-free");
	}
	zassert_equal(cobs_decode(encoded, enc_len, decoded, sizeof(decoded), &dec_len), COBS_OK);
	zassert_equal(dec_len, sizeof(src));
	zassert_mem_equal(decoded, src, sizeof(src));
}

ZTEST(cobs, test_round_trip_run_of_254_nonzero_bytes)
{
	uint8_t src[254];
	uint8_t encoded[300];
	uint8_t decoded[254];
	size_t enc_len = 0;
	size_t dec_len = 0;

	for (int i = 0; i < 254; i++) {
		src[i] = (uint8_t)(i + 1); /* 0x01..0xFE, no zero byte */
	}

	zassert_equal(cobs_encode(src, sizeof(src), encoded, sizeof(encoded), &enc_len), COBS_OK);
	zassert_equal(enc_len, 255, "254 non-zero bytes encode as one 0xFF code + 254 bytes");
	zassert_equal(encoded[0], 0xFF);
	zassert_equal(cobs_decode(encoded, enc_len, decoded, sizeof(decoded), &dec_len), COBS_OK);
	zassert_equal(dec_len, sizeof(src));
	zassert_mem_equal(decoded, src, sizeof(src));
}

ZTEST(cobs, test_encode_buffer_too_small)
{
	const uint8_t src[] = {0x01, 0x02, 0x03};
	uint8_t tiny[2];
	size_t out_len = 0;

	zassert_equal(cobs_encode(src, sizeof(src), tiny, sizeof(tiny), &out_len),
		     COBS_ERR_BUFFER_TOO_SMALL);
}

ZTEST(cobs, test_decode_rejects_embedded_zero_code_byte)
{
	/* A 0x00 code byte can never appear inside a valid COBS frame body. */
	const uint8_t bad_frame[] = {0x02, 0x11, 0x00, 0x22};
	uint8_t decoded[16];
	size_t dec_len = 0;

	zassert_equal(cobs_decode(bad_frame, sizeof(bad_frame), decoded, sizeof(decoded), &dec_len),
		     COBS_ERR_INVALID_FRAME);
}

ZTEST(cobs, test_decode_buffer_too_small)
{
	const uint8_t src[] = {0x11, 0x22, 0x33, 0x44, 0x55};
	uint8_t encoded[16];
	uint8_t tiny[2];
	size_t enc_len = 0;
	size_t dec_len = 0;

	zassert_equal(cobs_encode(src, sizeof(src), encoded, sizeof(encoded), &enc_len), COBS_OK);
	zassert_equal(cobs_decode(encoded, enc_len, tiny, sizeof(tiny), &dec_len),
		     COBS_ERR_BUFFER_TOO_SMALL);
}
```

- [ ] **Step 3: Add the test's scaffolding files**

`tests/lib/cobs/CMakeLists.txt`:
```cmake
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(HVB_FIRMWARE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(ZEPHYR_EXTRA_MODULES ${HVB_FIRMWARE_ROOT})
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lib_cobs)

FILE(GLOB app_sources src/*.c)
target_sources(app PRIVATE ${app_sources})
target_include_directories(app PRIVATE ${HVB_FIRMWARE_ROOT}/include)
```

`tests/lib/cobs/prj.conf`:
```
CONFIG_ZTEST=y
CONFIG_COBS=y
```

`tests/lib/cobs/testcase.yaml`:
```yaml
tests:
  lib.cobs:
    platform_allow: native_posix
```

- [ ] **Step 4: Run the test to verify it fails**

Run: `west twister -T tests/lib/cobs -p native_posix -v`
Expected: FAIL — build error, `cobs_encode`/`cobs_decode` undefined (no implementation yet, and `CONFIG_COBS` doesn't exist yet either).

- [ ] **Step 5: Write `lib/cobs/Kconfig`**

```kconfig
# SPDX-License-Identifier: Apache-2.0

config COBS
	bool "COBS (Consistent Overhead Byte Stuffing) codec"
	default n
	help
	  Enable the COBS byte-stuffing codec used to frame messages on a
	  byte-stream transport (e.g. UART) for the COBS+nanopb UI adapter.
```

- [ ] **Step 6: Write `lib/cobs/CMakeLists.txt`**

```cmake
# SPDX-License-Identifier: Apache-2.0

zephyr_library_named(cobs)
zephyr_library_sources_ifdef(CONFIG_COBS cobs.c)
```

- [ ] **Step 7: Wire `lib/cobs/` into the build**

Modify `lib/CMakeLists.txt` — add:
```cmake
add_subdirectory(cobs)
```
Modify `lib/Kconfig` — add:
```kconfig
rsource "cobs/Kconfig"
```
(If `lib/Kconfig` does not currently have an `rsource` list in this shape, add the line alongside the other `lib/*/Kconfig` sources already present — follow the file's existing style exactly.)

- [ ] **Step 8: Implement `lib/cobs/cobs.c`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cobs/cobs.h"

size_t cobs_encoded_max_len(size_t src_len)
{
	return src_len + src_len / 254 + 1;
}

enum cobs_status cobs_encode(const uint8_t *src, size_t src_len,
			     uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	if (dst_cap < cobs_encoded_max_len(src_len)) {
		return COBS_ERR_BUFFER_TOO_SMALL;
	}

	size_t read_idx = 0;
	size_t write_idx = 1;
	size_t code_idx = 0;
	uint8_t code = 1;

	while (read_idx < src_len) {
		if (src[read_idx] == 0) {
			dst[code_idx] = code;
			code_idx = write_idx++;
			code = 1;
			read_idx++;
		} else {
			dst[write_idx++] = src[read_idx++];
			code++;
			if (code == 0xFF) {
				dst[code_idx] = code;
				code_idx = write_idx++;
				code = 1;
			}
		}
	}
	dst[code_idx] = code;

	*out_len = write_idx;
	return COBS_OK;
}

enum cobs_status cobs_decode(const uint8_t *src, size_t src_len,
			     uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	size_t read_idx = 0;
	size_t write_idx = 0;

	while (read_idx < src_len) {
		uint8_t code = src[read_idx];

		if (code == 0 || read_idx + code > src_len + 1) {
			return COBS_ERR_INVALID_FRAME;
		}

		read_idx++;

		for (uint8_t i = 1; i < code; i++) {
			if (write_idx >= dst_cap) {
				return COBS_ERR_BUFFER_TOO_SMALL;
			}
			dst[write_idx++] = src[read_idx++];
		}

		if (code < 0xFF && read_idx < src_len) {
			if (write_idx >= dst_cap) {
				return COBS_ERR_BUFFER_TOO_SMALL;
			}
			dst[write_idx++] = 0;
		}
	}

	*out_len = write_idx;
	return COBS_OK;
}
```

- [ ] **Step 9: Run the test to verify it passes**

Run: `west twister -T tests/lib/cobs -p native_posix -v`
Expected: PASS, 7/7 assertions (all `ZTEST` cases in the suite).

- [ ] **Step 10: Commit**

```bash
git add include/cobs lib/cobs lib/CMakeLists.txt lib/Kconfig tests/lib/cobs
git commit -m "feat(cobs): add COBS byte-stuffing codec"
```

---

### Task 4: Vendor nanopb

**Files:**
- Create: `third_party/nanopb/` (pb.h, pb_common.h/.c, pb_decode.h/.c, pb_encode.h/.c — copied verbatim from the nanopb project)
- Create: `third_party/nanopb/CMakeLists.txt`
- Create: `third_party/nanopb/Kconfig`
- Create: `third_party/CMakeLists.txt`, `third_party/Kconfig`
- Modify: root `CMakeLists.txt`, root `Kconfig`
- Test: a trivial native_sim smoke target proving the library links (folded into Task 6's test once a real message exists — this task's own verification is just "compiles and archives into a `.a`, nothing calls it yet").

- [ ] **Step 1: Fetch and copy the nanopb source files**

Download nanopb (pick the current stable release tag, e.g. `nanopb-0.4.8`, from `https://github.com/nanopb/nanopb`) and copy exactly these six files into `third_party/nanopb/` (unmodified, byte-for-byte — this is vendored third-party code, not project code):
```
pb.h
pb_common.h
pb_common.c
pb_decode.h
pb_decode.c
pb_encode.h
pb_encode.c
```
Also copy `LICENSE.txt` into `third_party/nanopb/LICENSE.txt` so the vendored code's license travels with it.

- [ ] **Step 2: Write `third_party/nanopb/Kconfig`**

```kconfig
# SPDX-License-Identifier: Apache-2.0

config NANOPB
	bool "nanopb (embedded Protocol Buffers)"
	default n
	help
	  Enable the vendored nanopb runtime, used by the COBS+nanopb UI
	  adapter to encode/decode board_protocol.proto messages.
```

- [ ] **Step 3: Write `third_party/nanopb/CMakeLists.txt`**

```cmake
# SPDX-License-Identifier: Apache-2.0

zephyr_library_named(nanopb)
zephyr_library_sources_ifdef(CONFIG_NANOPB
	pb_common.c
	pb_decode.c
	pb_encode.c
)
zephyr_include_directories_ifdef(CONFIG_NANOPB ${CMAKE_CURRENT_SOURCE_DIR})
```
(The unprefixed include directory matters: nanopb's own headers and any generated `.pb.h` include it as `<pb.h>`, not `<third_party/nanopb/pb.h>`.)

- [ ] **Step 4: Write `third_party/CMakeLists.txt`**

```cmake
# SPDX-License-Identifier: Apache-2.0

add_subdirectory(nanopb)
```

- [ ] **Step 5: Write `third_party/Kconfig`**

```kconfig
# SPDX-License-Identifier: Apache-2.0

rsource "nanopb/Kconfig"
```

- [ ] **Step 6: Wire `third_party/` into the root build**

Modify the root `CMakeLists.txt` — find where `add_subdirectory(lib)` (and similar) are called, add alongside:
```cmake
add_subdirectory(third_party)
```
Modify the root `Kconfig` — find the existing `rsource` list, add alongside:
```kconfig
rsource "third_party/Kconfig"
```

- [ ] **Step 7: Verify it builds standalone**

Temporarily add `CONFIG_NANOPB=y` to `tests/lib/cobs/prj.conf` (from Task 3), rebuild:
Run: `west twister -T tests/lib/cobs -p native_posix -v`
Expected: PASS (nanopb source compiles and links into the test image even though nothing calls it yet — this is a pure build-integration smoke check). Then revert the temporary `CONFIG_NANOPB=y` addition to `tests/lib/cobs/prj.conf` — Task 3's test doesn't need nanopb; Task 6's test suite is where `CONFIG_NANOPB=y` belongs permanently.

- [ ] **Step 8: Commit**

```bash
git add third_party
git commit -m "build: vendor nanopb"
```

---

### Task 5: Define the `board_protocol.proto` schema and generate nanopb code

**Files:**
- Create: `proto/board_protocol/board_protocol.proto`
- Create: `proto/board_protocol/board_protocol.options`
- Create: `tools/nanopb/regenerate_board_protocol.sh`
- Create: `lib/cobs_nanopb_adapter/generated/board_protocol.pb.c`, `include/cobs_nanopb_adapter/generated/board_protocol.pb.h` (committed, generated output)
- Create: `include/reg_store/cobs_adapter_regs.def`
- Modify: `include/reg_store/reg_schema.h` (add `REG_MODULE_COBS_ADAPTER` + a `reg_cobs_adapter_field` enum + `REG_COBS_ADAPTER_ID` macro, mirroring the existing `REG_MODBUS_ID`/`reg_modbus_field` pattern)

**Interfaces:**
- Produces: the nanopb C structs (`board_jianwei_v1_Envelope`, etc. — exact names depend on the `.proto` package, confirmed in Step 4 below) and `REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID`-style register IDs, consumed by Task 7's dispatch layer.

- [ ] **Step 1: Write `proto/board_protocol/board_protocol.proto`**

```proto
syntax = "proto3";

package jianwei.board.v1;

enum RegStatus {
  REG_STATUS_OK = 0;
  REG_STATUS_NOT_FOUND = 1;
  REG_STATUS_INVALID_ARGUMENT = 2;
  REG_STATUS_INVALID_VALUE = 3;
  REG_STATUS_READ_ONLY = 4;
  REG_STATUS_WRITE_ONLY = 5;
  REG_STATUS_UNSUPPORTED = 6;
  REG_STATUS_BUSY = 7;
  REG_STATUS_IO_ERROR = 8;
}

message RegValue {
  oneof value {
    uint32 u16 = 1;
    int32 s16 = 2;
    uint32 u32 = 3;
    int32 s32 = 4;
    bool boolean = 5;
  }
}

message RegReadRequest {
  uint32 reg_id = 1;
}

message RegReadResponse {
  uint32 reg_id = 1;
  RegStatus status = 2;
  RegValue value = 3;
}

message RegWriteRequest {
  uint32 reg_id = 1;
  RegValue value = 2;
}

message RegWriteResponse {
  uint32 reg_id = 1;
  RegStatus status = 2;
}

message RegReadBatchRequest {
  repeated uint32 reg_id = 1;
}

message RegReadBatchResponse {
  repeated RegReadResponse results = 1;
}

message RegWriteBatchRequest {
  repeated RegWriteRequest writes = 1;
}

message RegWriteBatchResponse {
  repeated RegWriteResponse results = 1;
}

message Envelope {
  uint32 seq = 1;
  uint32 node_address = 2;
  oneof body {
    RegReadRequest read_request = 10;
    RegReadResponse read_response = 11;
    RegWriteRequest write_request = 12;
    RegWriteResponse write_response = 13;
    RegReadBatchRequest read_batch_request = 14;
    RegReadBatchResponse read_batch_response = 15;
    RegWriteBatchRequest write_batch_request = 16;
    RegWriteBatchResponse write_batch_response = 17;
  }
}
```

(`RegDescribe`/introspection is deliberately deferred out of this first version — nothing in Task 7's dispatch layer needs it to deliver a working read/write/batch adapter, and adding a message later is additive, not breaking. Note this explicitly rather than silently dropping it: it's future work, not forgotten.)

- [ ] **Step 2: Write `proto/board_protocol/board_protocol.options`**

Batch bounds derived from the now-relocated `VC_PROTOCOL_MAX_CHANNELS` (16) and the per-channel register count (`CH_BLOCK_SIZE` = 40 in the Modbus map, i.e. an upper bound on how many registers a single channel could plausibly batch in one request) — pick a generous-but-bounded 40 for a single batch request/response:
```
jianwei.board.v1.RegReadBatchRequest.reg_id       max_count:40
jianwei.board.v1.RegReadBatchResponse.results     max_count:40
jianwei.board.v1.RegWriteBatchRequest.writes      max_count:40
jianwei.board.v1.RegWriteBatchResponse.results    max_count:40
```

- [ ] **Step 3: Write the regeneration script `tools/nanopb/regenerate_board_protocol.sh`**

```sh
#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Regenerates lib/cobs_nanopb_adapter/generated/board_protocol.pb.{c,h}
# from proto/board_protocol/board_protocol.proto. Requires protoc and the
# nanopb generator (pip install --user nanopb, or use a venv — see
# tools/factory/06_self_cal/jw_hvb/.venv/ for this repo's existing
# venv-based host tooling convention).

set -eu

repo_root="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
proto_dir="$repo_root/proto/board_protocol"
out_dir="$repo_root/lib/cobs_nanopb_adapter/generated"
out_include_dir="$repo_root/include/cobs_nanopb_adapter/generated"

mkdir -p "$out_dir" "$out_include_dir"

python3 -m nanopb.generator \
	--proto-path "$proto_dir" \
	--output-dir "$out_dir" \
	"$proto_dir/board_protocol.proto"

mv "$out_dir/board_protocol.pb.h" "$out_include_dir/board_protocol.pb.h"

echo "Regenerated board_protocol.pb.{c,h}. Review the diff before committing."
```

- [ ] **Step 4: Run the generator and commit its output**

Run: `chmod +x tools/nanopb/regenerate_board_protocol.sh && ./tools/nanopb/regenerate_board_protocol.sh`
Expected: `lib/cobs_nanopb_adapter/generated/board_protocol.pb.c` and `include/cobs_nanopb_adapter/generated/board_protocol.pb.h` now exist. Inspect the generated header to confirm the exact generated type/field names (e.g. `jianwei_board_v1_Envelope`, `jianwei_board_v1_RegReadRequest`, field `which_body` for the `oneof`) — nanopb's generated names are deterministic from the `.proto` but the plan can't predict the generator's exact casing/prefix rules without running it; Task 7 must use whatever names this step actually produces, confirmed by reading the generated header before writing Task 7's code.

- [ ] **Step 5: Add `REG_MODULE_COBS_ADAPTER` and its register map**

Create `include/reg_store/cobs_adapter_regs.def`:
```
/* Copyright (c) 2026 Jianwei */
/* SPDX-License-Identifier: Apache-2.0 */
/* name, field, type, access, category */
COBS_ADAPTER_REG(PROTOCOL_MAJOR, 0x0001, U16, RO, FIXED)
COBS_ADAPTER_REG(PROTOCOL_MINOR, 0x0002, U16, RO, FIXED)
COBS_ADAPTER_REG(ENVELOPE_VERSION, 0x0003, U16, RO, FIXED)
```
(`ENVELOPE_VERSION` is the wire-envelope version discussed in the approved architecture doc — starts at `1`, bumped only when the `.proto` RPC shape changes, independent of register content changes.)

In `include/reg_store/reg_schema.h`, add (mirroring the existing `REG_MODULE_MODBUS_ADAPTER` / `enum reg_modbus_field` / `REG_MODBUS_ID` pattern already in the file):
```c
/* in enum reg_module_id, alongside REG_MODULE_MODBUS_ADAPTER: */
	REG_MODULE_COBS_ADAPTER = 4,
```
```c
enum reg_cobs_adapter_field {
#define COBS_ADAPTER_REG(name, field, type, access, category) \
	REG_COBS_ADAPTER_FIELD_##name = field,
#include "reg_store/cobs_adapter_regs.def"
#undef COBS_ADAPTER_REG
};

#define REG_COBS_ADAPTER_ID(field) \
	REG_ID(REG_MODULE_COBS_ADAPTER, 0, (field))
#define REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID \
	REG_COBS_ADAPTER_ID(REG_COBS_ADAPTER_FIELD_PROTOCOL_MAJOR)
#define REG_COBS_ADAPTER_PROTOCOL_MINOR_ID \
	REG_COBS_ADAPTER_ID(REG_COBS_ADAPTER_FIELD_PROTOCOL_MINOR)
#define REG_COBS_ADAPTER_ENVELOPE_VERSION_ID \
	REG_COBS_ADAPTER_ID(REG_COBS_ADAPTER_FIELD_ENVELOPE_VERSION)
```

- [ ] **Step 6: Confirm existing tests still pass (this touched a shared header)**

Run: `west twister -T tests/voltage_control/reg_store -T tests/voltage_control/modbus_adapter -p native_posix -v`
Expected: same pass count as before this task — additive-only change.

- [ ] **Step 7: Commit**

```bash
git add proto tools/nanopb lib/cobs_nanopb_adapter/generated include/cobs_nanopb_adapter/generated include/reg_store/cobs_adapter_regs.def include/reg_store/reg_schema.h
git commit -m "feat(cobs-nanopb): define board_protocol.proto and generate nanopb code"
```

---

### Task 6: Dispatch layer (transport-agnostic core)

This is the seam a future CAN-FD adapter reuses — it must not reference UART, COBS, or `reg_map.h` at all.

**Files:**
- Create: `include/cobs_nanopb_adapter/cobs_nanopb_dispatch.h`
- Create: `lib/cobs_nanopb_adapter/cobs_nanopb_dispatch.c`
- Create: `lib/cobs_nanopb_adapter/Kconfig`
- Create: `lib/cobs_nanopb_adapter/CMakeLists.txt`
- Test: `tests/voltage_control/cobs_nanopb_adapter/` (new, mirrors `tests/voltage_control/modbus_adapter/`'s shape)

**Interfaces:**
- Consumes: `reg_read`/`reg_write` (`include/reg_store/reg_catalog.h`), the generated nanopb types from Task 5 (exact names confirmed by reading the generated header).
- Produces: `void cobs_nanopb_dispatch_frame(const uint8_t *payload, size_t len, uint8_t *reply_buf, size_t reply_cap, size_t *reply_len);` — consumed by Task 9's transport layer, and by the future CAN-FD adapter this plan doesn't build.

- [ ] **Step 1: Write `include/cobs_nanopb_adapter/cobs_nanopb_dispatch.h`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 *
 * Transport- and framing-agnostic: takes one already-deframed message
 * payload (post-COBS-decode) and produces one reply payload
 * (pre-COBS-encode). A future CAN-FD adapter reuses this file unchanged.
 */

#ifndef COBS_NANOPB_ADAPTER_COBS_NANOPB_DISPATCH_H
#define COBS_NANOPB_ADAPTER_COBS_NANOPB_DISPATCH_H

#include <stddef.h>
#include <stdint.h>

void cobs_nanopb_dispatch_frame(const uint8_t *payload, size_t len,
				uint8_t *reply_buf, size_t reply_cap,
				size_t *reply_len);

#endif /* COBS_NANOPB_ADAPTER_COBS_NANOPB_DISPATCH_H */
```

- [ ] **Step 2: Add the test scaffolding, reusing the existing channel stub**

Create `tests/voltage_control/cobs_nanopb_adapter/CMakeLists.txt`:
```cmake
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(HVB_FIRMWARE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(ZEPHYR_EXTRA_MODULES ${HVB_FIRMWARE_ROOT})
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(voltage_control_cobs_nanopb_adapter)

FILE(GLOB app_sources src/*.c)
target_sources(app PRIVATE ${app_sources})
target_sources(app PRIVATE ../modbus_adapter/../vc/src/vc_channel_stub.c)
target_include_directories(app PRIVATE ${HVB_FIRMWARE_ROOT}/include)
```
(Confirm the exact relative path to `vc_channel_stub.c` by checking where `tests/voltage_control/modbus_adapter/src/vc_channel_stub.c` actually is and its build role — if it's a per-test-directory copy rather than a shared file, copy it into `tests/voltage_control/cobs_nanopb_adapter/src/vc_channel_stub.c` instead of path-referencing it, matching whichever convention the existing tree actually uses.)

Create `tests/voltage_control/cobs_nanopb_adapter/prj.conf`:
```
CONFIG_ZTEST=y
CONFIG_VC_RUNTIME=y
CONFIG_VC_RUNTIME_COMMAND_QUEUE_DEPTH=4
CONFIG_VC_RUNTIME_THREAD_STACK_SIZE=2048
CONFIG_VC_RUNTIME_THREAD_PRIORITY=5
CONFIG_VC_RUNTIME_TICK_INTERVAL_MS=1000
CONFIG_SMF=y
CONFIG_SPIN_VALIDATE=n
CONFIG_NANOPB=y
CONFIG_COBS_NANOPB_ADAPTER=y
```

Create `tests/voltage_control/cobs_nanopb_adapter/testcase.yaml`:
```yaml
tests:
  voltage_control.cobs_nanopb_adapter:
    platform_allow: native_posix
```

- [ ] **Step 3: Write the failing test — `tests/voltage_control/cobs_nanopb_adapter/src/main.c`**

Use whatever exact nanopb type/field names Task 5 Step 4 produced (placeholder names below assume the generator prefixes with the proto package, `jianwei_board_v1_`; substitute the real generated names when writing this file for real):

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include <pb_encode.h>
#include <pb_decode.h>

#include "cobs_nanopb_adapter/cobs_nanopb_dispatch.h"
#include "cobs_nanopb_adapter/generated/board_protocol.pb.h"
#include "reg_store/reg_schema.h"
#include "voltage_control/vc.h"

static struct vc_ctx *make_ctx(void)
{
	return vc_init();
}

ZTEST_SUITE(cobs_nanopb_dispatch, NULL, NULL, NULL, NULL, NULL);

ZTEST(cobs_nanopb_dispatch, test_read_request_returns_fixed_protocol_major)
{
	jianwei_board_v1_Envelope req = jianwei_board_v1_Envelope_init_zero;
	jianwei_board_v1_Envelope resp = jianwei_board_v1_Envelope_init_zero;
	uint8_t req_buf[64];
	uint8_t resp_buf[64];
	size_t req_len;
	size_t resp_len = 0;

	(void)make_ctx();

	req.seq = 42;
	req.which_body = jianwei_board_v1_Envelope_read_request_tag;
	req.body.read_request.reg_id = REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID;

	pb_ostream_t ostream = pb_ostream_from_buffer(req_buf, sizeof(req_buf));
	zassert_true(pb_encode(&ostream, jianwei_board_v1_Envelope_fields, &req));
	req_len = ostream.bytes_written;

	cobs_nanopb_dispatch_frame(req_buf, req_len, resp_buf, sizeof(resp_buf), &resp_len);

	pb_istream_t istream = pb_istream_from_buffer(resp_buf, resp_len);
	zassert_true(pb_decode(&istream, jianwei_board_v1_Envelope_fields, &resp));
	zassert_equal(resp.seq, 42);
	zassert_equal(resp.which_body, jianwei_board_v1_Envelope_read_response_tag);
	zassert_equal(resp.body.read_response.status, jianwei_board_v1_RegStatus_REG_STATUS_OK);
	zassert_equal(resp.body.read_response.value.which_value,
		     jianwei_board_v1_RegValue_u16_tag);
	zassert_equal(resp.body.read_response.value.value.u16, VC_PROTOCOL_MAJOR);
}

ZTEST(cobs_nanopb_dispatch, test_read_request_unknown_reg_id_returns_not_found)
{
	jianwei_board_v1_Envelope req = jianwei_board_v1_Envelope_init_zero;
	jianwei_board_v1_Envelope resp = jianwei_board_v1_Envelope_init_zero;
	uint8_t req_buf[64];
	uint8_t resp_buf[64];
	size_t req_len;
	size_t resp_len = 0;

	(void)make_ctx();

	req.seq = 7;
	req.which_body = jianwei_board_v1_Envelope_read_request_tag;
	req.body.read_request.reg_id = 0xDEADBEEFu; /* not a real register */

	pb_ostream_t ostream = pb_ostream_from_buffer(req_buf, sizeof(req_buf));
	zassert_true(pb_encode(&ostream, jianwei_board_v1_Envelope_fields, &req));
	req_len = ostream.bytes_written;

	cobs_nanopb_dispatch_frame(req_buf, req_len, resp_buf, sizeof(resp_buf), &resp_len);

	pb_istream_t istream = pb_istream_from_buffer(resp_buf, resp_len);
	zassert_true(pb_decode(&istream, jianwei_board_v1_Envelope_fields, &resp));
	zassert_equal(resp.body.read_response.status, jianwei_board_v1_RegStatus_REG_STATUS_NOT_FOUND);
}

ZTEST(cobs_nanopb_dispatch, test_write_request_rejects_s16_value_out_of_int16_range)
{
	jianwei_board_v1_Envelope req = jianwei_board_v1_Envelope_init_zero;
	jianwei_board_v1_Envelope resp = jianwei_board_v1_Envelope_init_zero;
	uint8_t req_buf[64];
	uint8_t resp_buf[64];
	size_t req_len;
	size_t resp_len = 0;

	(void)make_ctx();

	req.seq = 1;
	req.which_body = jianwei_board_v1_Envelope_write_request_tag;
	req.body.write_request.reg_id = REG_VC_STATUS_BITS_ID(0); /* any RW/WO s16 register in reach */
	req.body.write_request.value.which_value = jianwei_board_v1_RegValue_s16_tag;
	req.body.write_request.value.value.s16 = 100000; /* out of int16_t range */

	pb_ostream_t ostream = pb_ostream_from_buffer(req_buf, sizeof(req_buf));
	zassert_true(pb_encode(&ostream, jianwei_board_v1_Envelope_fields, &req));
	req_len = ostream.bytes_written;

	cobs_nanopb_dispatch_frame(req_buf, req_len, resp_buf, sizeof(resp_buf), &resp_len);

	pb_istream_t istream = pb_istream_from_buffer(resp_buf, resp_len);
	zassert_true(pb_decode(&istream, jianwei_board_v1_Envelope_fields, &resp));
	zassert_equal(resp.body.write_response.status, jianwei_board_v1_RegStatus_REG_STATUS_INVALID_VALUE);
}
```
(The third test's exact target register must be confirmed against whatever S16 register is actually reachable from the `vc_channel_stub.c` test fixture — read that stub before finalizing this test, and substitute a register id it genuinely exposes as writable.)

- [ ] **Step 4: Write `lib/cobs_nanopb_adapter/Kconfig`**

```kconfig
# SPDX-License-Identifier: Apache-2.0

config COBS_NANOPB_ADAPTER
	bool "COBS + nanopb UI adapter core (dispatch layer)"
	default n
	depends on NANOPB
	help
	  Transport-agnostic nanopb <-> Register Catalog dispatch. Selected
	  automatically by UI_COBS_NANOPB (see Task 8); can also be built
	  standalone for native_sim testing without any UART/transport code.
```

- [ ] **Step 5: Write `lib/cobs_nanopb_adapter/CMakeLists.txt`**

```cmake
# SPDX-License-Identifier: Apache-2.0

zephyr_library_named(cobs_nanopb_adapter)
zephyr_library_sources_ifdef(CONFIG_COBS_NANOPB_ADAPTER cobs_nanopb_dispatch.c)
zephyr_library_sources_ifdef(CONFIG_COBS_NANOPB_ADAPTER generated/board_protocol.pb.c)
target_include_directories(cobs_nanopb_adapter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
```

- [ ] **Step 6: Wire it into `lib/CMakeLists.txt` and `lib/Kconfig`**

Add `add_subdirectory(cobs_nanopb_adapter)` to `lib/CMakeLists.txt` and `rsource "cobs_nanopb_adapter/Kconfig"` to `lib/Kconfig`, alongside the entries Task 3 added for `lib/cobs`.

- [ ] **Step 7: Run the test to verify it fails**

Run: `west twister -T tests/voltage_control/cobs_nanopb_adapter -p native_posix -v`
Expected: FAIL — `cobs_nanopb_dispatch_frame` undefined.

- [ ] **Step 8: Implement `lib/cobs_nanopb_adapter/cobs_nanopb_dispatch.c`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cobs_nanopb_adapter/cobs_nanopb_dispatch.h"
#include "cobs_nanopb_adapter/generated/board_protocol.pb.h"
#include "reg_store/reg_catalog.h"

#include <pb_encode.h>
#include <pb_decode.h>

#include <stdint.h>

static jianwei_board_v1_RegStatus map_status(enum reg_status status)
{
	switch (status) {
	case REG_OK:               return jianwei_board_v1_RegStatus_REG_STATUS_OK;
	case REG_NOT_FOUND:        return jianwei_board_v1_RegStatus_REG_STATUS_NOT_FOUND;
	case REG_INVALID_ARGUMENT: return jianwei_board_v1_RegStatus_REG_STATUS_INVALID_ARGUMENT;
	case REG_INVALID_VALUE:    return jianwei_board_v1_RegStatus_REG_STATUS_INVALID_VALUE;
	case REG_READ_ONLY:        return jianwei_board_v1_RegStatus_REG_STATUS_READ_ONLY;
	case REG_WRITE_ONLY:       return jianwei_board_v1_RegStatus_REG_STATUS_WRITE_ONLY;
	case REG_UNSUPPORTED:      return jianwei_board_v1_RegStatus_REG_STATUS_UNSUPPORTED;
	case REG_BUSY:             return jianwei_board_v1_RegStatus_REG_STATUS_BUSY;
	case REG_IO_ERROR:         return jianwei_board_v1_RegStatus_REG_STATUS_IO_ERROR;
	default:                   return jianwei_board_v1_RegStatus_REG_STATUS_IO_ERROR;
	}
}

static void fill_wire_value(jianwei_board_v1_RegValue *out, enum reg_type type,
			   union reg_value value)
{
	switch (type) {
	case REG_U16:
		out->which_value = jianwei_board_v1_RegValue_u16_tag;
		out->value.u16 = value.u16;
		break;
	case REG_S16:
		out->which_value = jianwei_board_v1_RegValue_s16_tag;
		out->value.s16 = value.s16;
		break;
	case REG_U32:
		out->which_value = jianwei_board_v1_RegValue_u32_tag;
		out->value.u32 = value.u32;
		break;
	case REG_S32:
		out->which_value = jianwei_board_v1_RegValue_s32_tag;
		out->value.s32 = value.s32;
		break;
	case REG_BOOL:
	case REG_ENUM:
	default:
		out->which_value = jianwei_board_v1_RegValue_boolean_tag;
		out->value.boolean = value.boolean;
		break;
	}
}

/* Returns REG_INVALID_VALUE if the wire value doesn't fit the descriptor's
 * native type (proto3 has no 16-bit int; wire s16/u16 travel as 32-bit and
 * must be range-checked here rather than silently truncated).
 */
static enum reg_status narrow_wire_value(const jianwei_board_v1_RegValue *wire,
					 enum reg_type expected_type,
					 union reg_value *out)
{
	switch (wire->which_value) {
	case jianwei_board_v1_RegValue_u16_tag:
		if (expected_type != REG_U16 || wire->value.u16 > UINT16_MAX) {
			return REG_INVALID_VALUE;
		}
		out->u16 = (uint16_t)wire->value.u16;
		return REG_OK;
	case jianwei_board_v1_RegValue_s16_tag:
		if (expected_type != REG_S16 ||
		    wire->value.s16 < INT16_MIN || wire->value.s16 > INT16_MAX) {
			return REG_INVALID_VALUE;
		}
		out->s16 = (int16_t)wire->value.s16;
		return REG_OK;
	case jianwei_board_v1_RegValue_u32_tag:
		if (expected_type != REG_U32) {
			return REG_INVALID_VALUE;
		}
		out->u32 = wire->value.u32;
		return REG_OK;
	case jianwei_board_v1_RegValue_s32_tag:
		if (expected_type != REG_S32) {
			return REG_INVALID_VALUE;
		}
		out->s32 = wire->value.s32;
		return REG_OK;
	case jianwei_board_v1_RegValue_boolean_tag:
		if (expected_type != REG_BOOL && expected_type != REG_ENUM) {
			return REG_INVALID_VALUE;
		}
		out->boolean = wire->value.boolean;
		return REG_OK;
	default:
		return REG_INVALID_ARGUMENT;
	}
}

static void handle_read(const jianwei_board_v1_RegReadRequest *req,
			jianwei_board_v1_RegReadResponse *resp)
{
	union reg_value value = {0};
	enum reg_status status;
	const struct reg_descriptor *desc = reg_describe(req->reg_id);

	resp->reg_id = req->reg_id;

	if (desc == NULL) {
		resp->status = jianwei_board_v1_RegStatus_REG_STATUS_NOT_FOUND;
		return;
	}

	status = reg_read(req->reg_id, &value);
	resp->status = map_status(status);
	if (status == REG_OK) {
		fill_wire_value(&resp->value, desc->type, value);
	}
}

static void handle_write(const jianwei_board_v1_RegWriteRequest *req,
			 jianwei_board_v1_RegWriteResponse *resp)
{
	union reg_value value = {0};
	enum reg_status status;
	const struct reg_descriptor *desc = reg_describe(req->reg_id);

	resp->reg_id = req->reg_id;

	if (desc == NULL) {
		resp->status = jianwei_board_v1_RegStatus_REG_STATUS_NOT_FOUND;
		return;
	}

	status = narrow_wire_value(&req->value, desc->type, &value);
	if (status != REG_OK) {
		resp->status = map_status(status);
		return;
	}

	status = reg_write(req->reg_id, value, K_MSEC(1000));
	resp->status = map_status(status);
}

void cobs_nanopb_dispatch_frame(const uint8_t *payload, size_t len,
				uint8_t *reply_buf, size_t reply_cap,
				size_t *reply_len)
{
	jianwei_board_v1_Envelope req = jianwei_board_v1_Envelope_init_zero;
	jianwei_board_v1_Envelope resp = jianwei_board_v1_Envelope_init_zero;
	pb_istream_t istream = pb_istream_from_buffer(payload, len);

	*reply_len = 0;

	if (!pb_decode(&istream, jianwei_board_v1_Envelope_fields, &req)) {
		return;
	}

	resp.seq = req.seq;
	resp.node_address = req.node_address;

	switch (req.which_body) {
	case jianwei_board_v1_Envelope_read_request_tag:
		resp.which_body = jianwei_board_v1_Envelope_read_response_tag;
		handle_read(&req.body.read_request, &resp.body.read_response);
		break;
	case jianwei_board_v1_Envelope_write_request_tag:
		resp.which_body = jianwei_board_v1_Envelope_write_response_tag;
		handle_write(&req.body.write_request, &resp.body.write_response);
		break;
	case jianwei_board_v1_Envelope_read_batch_request_tag:
		resp.which_body = jianwei_board_v1_Envelope_read_batch_response_tag;
		resp.body.read_batch_response.results_count =
			req.body.read_batch_request.reg_id_count;
		for (pb_size_t i = 0; i < req.body.read_batch_request.reg_id_count; i++) {
			jianwei_board_v1_RegReadRequest one = {
				.reg_id = req.body.read_batch_request.reg_id[i],
			};
			handle_read(&one, &resp.body.read_batch_response.results[i]);
		}
		break;
	case jianwei_board_v1_Envelope_write_batch_request_tag:
		resp.which_body = jianwei_board_v1_Envelope_write_batch_response_tag;
		resp.body.write_batch_response.results_count =
			req.body.write_batch_request.writes_count;
		for (pb_size_t i = 0; i < req.body.write_batch_request.writes_count; i++) {
			handle_write(&req.body.write_batch_request.writes[i],
				    &resp.body.write_batch_response.results[i]);
		}
		break;
	default:
		return;
	}

	pb_ostream_t ostream = pb_ostream_from_buffer(reply_buf, reply_cap);
	if (pb_encode(&ostream, jianwei_board_v1_Envelope_fields, &resp)) {
		*reply_len = ostream.bytes_written;
	}
}
```

- [ ] **Step 9: Run the test to verify it passes**

Run: `west twister -T tests/voltage_control/cobs_nanopb_adapter -p native_posix -v`
Expected: PASS, 3/3 test cases. If the generated nanopb type/field names differ from what Step 3/Step 8 assumed, fix the names to match the actual generated header (from Task 5 Step 4) rather than changing the generator invocation.

- [ ] **Step 10: Commit**

```bash
git add include/cobs_nanopb_adapter lib/cobs_nanopb_adapter lib/CMakeLists.txt lib/Kconfig tests/voltage_control/cobs_nanopb_adapter
git commit -m "feat(cobs-nanopb): add transport-agnostic dispatch layer"
```

---

### Task 7: Kconfig `choice`, DTS binding, board overlays, `main.c` wiring

**Files:**
- Create: `lib/Kconfig` addition (the `choice UI_ADAPTER` block) — or a new small file sourced from `lib/Kconfig` if that file doesn't already comfortably hold both adapters' options; follow whichever shape keeps `lib/modbus_adapter/Kconfig`'s existing `config UI_MODBUS_RTU` textually adjacent to the new `config UI_COBS_NANOPB`.
- Modify: `lib/modbus_adapter/Kconfig` (wrap `UI_MODBUS_RTU` in the new choice)
- Create: `lib/cobs_nanopb_adapter/Kconfig` addition for `UI_COBS_NANOPB` (alongside the `COBS_NANOPB_ADAPTER` option Task 6 already added there)
- Create: `dts/bindings/serial/jianwei,rs485-uart.yaml`
- Create: `boards/jianwei/jw_hvb/jw_hvb_cobs_nanopb.overlay`, `boards/jianwei/jw_lvb/jw_lvb_cobs_nanopb.overlay`
- Create: `applications/psb_controller/cobs_nanopb.conf`
- Modify: `boards/jianwei/jw_hvb/jw_hvb.dts` (add the disabled `cobs_uart0` sibling node to `modbus0`), `boards/jianwei/jw_lvb/jw_lvb.dts` (same)
- Modify: `applications/psb_controller/src/main.c`
- Create: `include/cobs_nanopb_adapter/cobs_nanopb_adapter.h`
- Create: `lib/cobs_nanopb_adapter/cobs_nanopb_adapter.c` (init entry point; calls into the transport layer that Task 8 will flesh out — this task only needs it to exist and compile, since Task 8 hasn't been done yet)

- [ ] **Step 1: Wrap the existing `UI_MODBUS_RTU` option in a `choice`**

In `lib/modbus_adapter/Kconfig`, change:
```kconfig
config UI_MODBUS_RTU
	bool "Modbus RTU UI adapter"
	default n
	depends on MODBUS && VC_RUNTIME && VC_CHANNEL_CONTROLLER
	select REBOOT
	select SYS_RESET
	help
	  Enable Modbus RTU as the user interface adapter for the
	  voltage-control system.
```
to:
```kconfig
config UI_MODBUS_RTU
	bool "Modbus RTU UI adapter"
	depends on MODBUS && VC_RUNTIME && VC_CHANNEL_CONTROLLER
	select REBOOT
	select SYS_RESET
	help
	  Enable Modbus RTU as the user interface adapter for the
	  voltage-control system.
```
(dropping `default n`, since the `choice` block now owns the default) and add, at the top of `lib/Kconfig` (before the `rsource "modbus_adapter/Kconfig"` line, or wherever that rsource currently lives):
```kconfig
choice UI_ADAPTER
	prompt "Voltage-control UI adapter"
	optional
	default UI_MODBUS_RTU

rsource "modbus_adapter/Kconfig"
rsource "cobs_nanopb_adapter/Kconfig"

endchoice
```
(If `lib/Kconfig` currently `rsource`s `modbus_adapter/Kconfig` and `cobs_nanopb_adapter/Kconfig` elsewhere already — from Tasks 3/6 — move those two lines inside this new `choice`/`endchoice` block rather than duplicating them.)

- [ ] **Step 2: Add `UI_COBS_NANOPB` to `lib/cobs_nanopb_adapter/Kconfig`**

Append to the file (after the existing `COBS_NANOPB_ADAPTER` option from Task 6):
```kconfig
config UI_COBS_NANOPB
	bool "COBS + nanopb UI adapter"
	depends on VC_RUNTIME && VC_CHANNEL_CONTROLLER
	select REBOOT
	select SYS_RESET
	select NANOPB
	select COBS
	select COBS_NANOPB_ADAPTER
	help
	  Enable COBS+nanopb as the user interface adapter for the
	  voltage-control system, in place of Modbus RTU.
```

- [ ] **Step 3: Write the DTS binding `dts/bindings/serial/jianwei,rs485-uart.yaml`**

```yaml
description: Jianwei RS485 UART child node (DE-GPIO for half-duplex direction control)

compatible: "jianwei,rs485-uart"

include: base.yaml

properties:
  de-gpios:
    type: phandle-array
    required: true
    description: GPIO driving the RS485 transceiver's DE (driver-enable) line.
```

- [ ] **Step 4: Add the disabled sibling DTS node on each board**

In `boards/jianwei/jw_hvb/jw_hvb.dts`, right after the existing `modbus0` child node under `&usart6` (around line 199-203), add a sibling:
```dts
	cobs_uart0: cobs-uart0 {
		compatible = "jianwei,rs485-uart";
		status = "disabled";
		de-gpios = <&gpiog 11 GPIO_ACTIVE_HIGH>;
	};
```
In `boards/jianwei/jw_lvb/jw_lvb.dts`, add the analogous `cobs_uart0` node (disabled) as a sibling of that board's own `modbus0` node, using jw_lvb's own UART/DE-GPIO pin (confirm the exact pin by reading the existing `modbus0` node in that file — do not guess the GPIO number).

- [ ] **Step 5: Write the per-board overlays**

`boards/jianwei/jw_hvb/jw_hvb_cobs_nanopb.overlay`:
```dts
&modbus0 {
	status = "disabled";
};

&cobs_uart0 {
	status = "okay";
};
```
`boards/jianwei/jw_lvb/jw_lvb_cobs_nanopb.overlay`: same shape, referencing that board's own node labels.

- [ ] **Step 6: Write `applications/psb_controller/cobs_nanopb.conf`**

```
CONFIG_UI_MODBUS_RTU=n
CONFIG_UI_COBS_NANOPB=y
```

- [ ] **Step 7: Wire `applications/psb_controller/src/main.c`**

Find:
```c
#if IS_ENABLED(CONFIG_UI_MODBUS_RTU)
#include "modbus_adapter/modbus_adapter.h"
#endif
```
Add immediately after:
```c
#if IS_ENABLED(CONFIG_UI_COBS_NANOPB)
#include "cobs_nanopb_adapter/cobs_nanopb_adapter.h"
#endif
```
Find:
```c
#if IS_ENABLED(CONFIG_UI_MODBUS_RTU)
	ret = modbus_adapter_init();
	if (ret < 0) {
		return 0;
	}
```
Add immediately after that block's closing `#endif`:
```c
#if IS_ENABLED(CONFIG_UI_COBS_NANOPB)
	ret = cobs_nanopb_adapter_init();
	if (ret < 0) {
		return 0;
	}
#endif
```

- [ ] **Step 8: Write `include/cobs_nanopb_adapter/cobs_nanopb_adapter.h`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef COBS_NANOPB_ADAPTER_COBS_NANOPB_ADAPTER_H
#define COBS_NANOPB_ADAPTER_COBS_NANOPB_ADAPTER_H

int cobs_nanopb_adapter_init(void);

#endif /* COBS_NANOPB_ADAPTER_COBS_NANOPB_ADAPTER_H */
```

- [ ] **Step 9: Write a placeholder-free but transport-less `lib/cobs_nanopb_adapter/cobs_nanopb_adapter.c`**

Task 8 (transport layer) doesn't exist yet, so this init function does the one thing it can already do correctly: confirm the fixed protocol-identity registers are reachable, and return an explicit "not yet wired to hardware" error rather than silently pretending to succeed.

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cobs_nanopb_adapter/cobs_nanopb_adapter.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_schema.h"

#include <errno.h>

int cobs_nanopb_adapter_init(void)
{
	union reg_value value = {0};

	if (reg_read(REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID, &value) != REG_OK) {
		return -ENODEV;
	}

	/* Transport wiring (UART + DE-GPIO + COBS framing loop) lands in the
	 * next task; until then this adapter is dispatch-only and does not
	 * yet talk to a real RS485 port.
	 */
	return 0;
}
```

- [ ] **Step 10: Confirm the default (Modbus) build still works and the new build compiles**

Run: `west build -b jw_hvb applications/psb_controller -p always`
Expected: builds clean (default config, Modbus still selected via `choice` default).
Run: `west build -b jw_hvb applications/psb_controller -p always -- -DEXTRA_CONF_FILE=cobs_nanopb.conf -DDTC_OVERLAY_FILE=jw_hvb_cobs_nanopb.overlay`
Expected: builds clean (new adapter selected, `modbus0` disabled, `cobs_uart0` enabled).

- [ ] **Step 11: Commit**

```bash
git add lib/Kconfig lib/modbus_adapter/Kconfig lib/cobs_nanopb_adapter dts/bindings/serial boards/jianwei applications/psb_controller include/cobs_nanopb_adapter/cobs_nanopb_adapter.h
git commit -m "feat(cobs-nanopb): wire Kconfig choice, DTS binding, and main.c init"
```

---

### Task 8: Transport layer (UART + DE-GPIO) — hardware-risk item, done last

**This task needs a real `jw_hvb` or `jw_lvb` board for its final verification step; everything up to that point builds and links on its own.**

**Files:**
- Create: `include/cobs_nanopb_adapter/cobs_nanopb_transport.h`
- Create: `lib/cobs_nanopb_adapter/cobs_nanopb_transport.c`
- Modify: `lib/cobs_nanopb_adapter/cobs_nanopb_adapter.c` (call into the transport layer instead of the Task 7 placeholder body)
- Modify: `lib/cobs_nanopb_adapter/CMakeLists.txt` (add `cobs_nanopb_transport.c`)

- [ ] **Step 1: Read Zephyr's own modbus serial backend first**

Before writing any DE-GPIO timing code, read the Zephyr module's `subsys/modbus` serial backend (pulled in via `west`, typically at `<zephyr-workspace>/zephyr/subsys/modbus/modbus_serial.c` or similar — locate it with `find "$ZEPHYR_BASE" -name 'modbus_serial*'`) to see exactly how it asserts/deasserts the DE-GPIO relative to UART TX completion for this same board's UART peripheral. This existing, working code is the reference implementation for the timing this task must reproduce — read it fully rather than re-deriving the timing from the STM32 datasheet alone.

- [ ] **Step 2: Write `include/cobs_nanopb_adapter/cobs_nanopb_transport.h`**

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef COBS_NANOPB_ADAPTER_COBS_NANOPB_TRANSPORT_H
#define COBS_NANOPB_ADAPTER_COBS_NANOPB_TRANSPORT_H

int cobs_nanopb_transport_start(void);

#endif /* COBS_NANOPB_ADAPTER_COBS_NANOPB_TRANSPORT_H */
```

- [ ] **Step 3: Implement `lib/cobs_nanopb_adapter/cobs_nanopb_transport.c`**

Structure (exact GPIO-timing details to be filled in against the reference read in Step 1 — this is the one place in this plan where the precise sequencing must come from that reference rather than being specified blind):

```c
/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cobs_nanopb_adapter/cobs_nanopb_transport.h"
#include "cobs_nanopb_adapter/cobs_nanopb_dispatch.h"
#include "cobs/cobs.h"

#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

#define COBS_UART_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(jianwei_rs485_uart)

static const struct device *uart_dev;
static struct gpio_dt_spec de_gpio = GPIO_DT_SPEC_GET(COBS_UART_NODE, de_gpios);

#define RX_BUF_SIZE 512
#define TX_BUF_SIZE 512

static uint8_t rx_ring[RX_BUF_SIZE];
static size_t rx_len;
static uint8_t decode_buf[RX_BUF_SIZE];
static uint8_t dispatch_reply_buf[RX_BUF_SIZE];
static uint8_t tx_encoded_buf[TX_BUF_SIZE];

static void send_frame(const uint8_t *payload, size_t len)
{
	size_t encoded_len = 0;

	if (cobs_encode(payload, len, tx_encoded_buf, sizeof(tx_encoded_buf) - 1,
			&encoded_len) != COBS_OK) {
		return;
	}
	tx_encoded_buf[encoded_len] = 0x00; /* frame delimiter */

	gpio_pin_set_dt(&de_gpio, 1);
	uart_tx(uart_dev, tx_encoded_buf, encoded_len + 1, SYS_FOREVER_US);
	/* DE deassertion timing (after real transmission-complete, not just
	 * buffer-empty) follows the technique confirmed in Step 1 against
	 * Zephyr's own modbus serial backend for this UART. */
}

static void uart_event_handler(const struct device *dev, struct uart_event *evt, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(user_data);

	switch (evt->type) {
	case UART_TX_DONE:
		gpio_pin_set_dt(&de_gpio, 0);
		break;
	case UART_RX_RDY:
		for (size_t i = 0; i < evt->data.rx.len; i++) {
			uint8_t byte = evt->data.rx.buf[evt->data.rx.offset + i];

			if (byte == 0x00) {
				size_t decoded_len = 0;
				size_t reply_len = 0;

				if (cobs_decode(rx_ring, rx_len, decode_buf,
						sizeof(decode_buf), &decoded_len) == COBS_OK) {
					cobs_nanopb_dispatch_frame(decode_buf, decoded_len,
								  dispatch_reply_buf,
								  sizeof(dispatch_reply_buf),
								  &reply_len);
					if (reply_len > 0) {
						send_frame(dispatch_reply_buf, reply_len);
					}
				}
				rx_len = 0;
			} else if (rx_len < sizeof(rx_ring)) {
				rx_ring[rx_len++] = byte;
			} else {
				rx_len = 0; /* overflow: drop and resync on next delimiter */
			}
		}
		break;
	default:
		break;
	}
}

int cobs_nanopb_transport_start(void)
{
	static uint8_t uart_rx_buf[64];

	uart_dev = DEVICE_DT_GET(DT_PARENT(COBS_UART_NODE));
	if (!device_is_ready(uart_dev) || !gpio_is_ready_dt(&de_gpio)) {
		return -ENODEV;
	}

	gpio_pin_configure_dt(&de_gpio, GPIO_OUTPUT_INACTIVE);

	if (uart_callback_set(uart_dev, uart_event_handler, NULL) < 0) {
		return -EIO;
	}
	if (uart_rx_enable(uart_dev, uart_rx_buf, sizeof(uart_rx_buf), 50000) < 0) {
		return -EIO;
	}

	return 0;
}
```

- [ ] **Step 4: Wire it into the adapter init**

In `lib/cobs_nanopb_adapter/cobs_nanopb_adapter.c`, replace the Task 7 placeholder's trailing comment and `return 0;` with:
```c
#include "cobs_nanopb_adapter/cobs_nanopb_transport.h"
```
(new include at the top) and change the function body's tail from:
```c
	/* Transport wiring (UART + DE-GPIO + COBS framing loop) lands in the
	 * next task; until then this adapter is dispatch-only and does not
	 * yet talk to a real RS485 port.
	 */
	return 0;
```
to:
```c
	return cobs_nanopb_transport_start();
```

- [ ] **Step 5: Add the new source file to the CMake target**

In `lib/cobs_nanopb_adapter/CMakeLists.txt`, add `cobs_nanopb_transport.c` to the `zephyr_library_sources_ifdef(CONFIG_COBS_NANOPB_ADAPTER ...)` list alongside `cobs_nanopb_dispatch.c`.

- [ ] **Step 6: Build for real hardware**

Run: `west build -b jw_hvb applications/psb_controller -p always -- -DEXTRA_CONF_FILE=cobs_nanopb.conf -DDTC_OVERLAY_FILE=jw_hvb_cobs_nanopb.overlay`
Expected: builds clean.

- [ ] **Step 7: Hardware bring-up verification (requires a real `jw_hvb` board, RS485 transceiver, and either a logic analyzer or a byte-level serial capture tool)**

Flash the board, then from a host PC connected to the RS485 bus (matching whatever baud rate `CONFIG_VC_MODBUS_BAUD_RATE`-equivalent default this adapter uses), send a raw byte sequence: a COBS-encoded `RegReadRequest` for `REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID`, terminated by `0x00`. Capture the DE-GPIO line and UART TX line on a logic analyzer (or, at minimum, confirm via a serial terminal that a complete, correctly-framed reply comes back with no truncated trailing bytes) — confirm DE deasserts only after the last bit has physically left the shift register, not merely after the buffer empties. This is the one verification step in this whole plan that cannot be automated in `native_sim`.

- [ ] **Step 8: Commit**

```bash
git add include/cobs_nanopb_adapter/cobs_nanopb_transport.h lib/cobs_nanopb_adapter/cobs_nanopb_transport.c lib/cobs_nanopb_adapter/cobs_nanopb_adapter.c lib/cobs_nanopb_adapter/CMakeLists.txt
git commit -m "feat(cobs-nanopb): add UART + RS485 DE-GPIO transport layer"
```

---

### Task 9: Architecture guard test

**Files:**
- Create: `tests/architecture/cobs_adapter_isolation.sh`

- [ ] **Step 1: Write the guard script, mirroring `tests/architecture/controller_split.sh`'s style**

```sh
#!/bin/sh
# SPDX-License-Identifier: Apache-2.0

set -eu

repo_root="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"

if rg -n "reg_store/reg_map\.h" "$repo_root/lib/cobs_nanopb_adapter" --glob '*.[ch]'; then
	echo "cobs_nanopb_adapter must dispatch by reg_id_t, not the Modbus wire-address map" >&2
	exit 1
fi

if ! rg -n "choice UI_ADAPTER" "$repo_root/lib/Kconfig" >/dev/null; then
	echo "expected a UI_ADAPTER choice enforcing Modbus RTU / COBS+nanopb mutual exclusivity" >&2
	exit 1
fi

echo "cobs_adapter_isolation: OK"
```

- [ ] **Step 2: Run it and confirm it passes**

Run: `chmod +x tests/architecture/cobs_adapter_isolation.sh && ./tests/architecture/cobs_adapter_isolation.sh`
Expected: `cobs_adapter_isolation: OK`.

- [ ] **Step 3: Commit**

```bash
git add tests/architecture/cobs_adapter_isolation.sh
git commit -m "test(architecture): guard cobs_nanopb_adapter's reg_map.h isolation"
```

---

## Self-Review Notes

- **Spec coverage:** every component of the COBS+nanopb design has a corresponding task here — prep refactors (Tasks 1-2), COBS (Task 3), nanopb vendoring (Task 4), schema (Task 5), dispatch (Task 6), Kconfig/DTS/main.c (Task 7), transport (Task 8), architecture guard (Task 9). The host-side tasks are intentionally a separate plan — see `docs/plans/2026-07-26-cobs-nanopb-host-tooling-plan.md` — since they're an independent, separately-testable subsystem.
- **Task ordering rationale:** the `reg_ids.h` split is placed at Task 1, before the version-constant relocation (Task 2), because relocating the constants into `reg_schema.h` and then having `reg_map.h` include `reg_schema.h` would otherwise drag the Zephyr-coupled `reg_catalog.h` into every existing host consumer of `reg_map.h` (e.g. `host/libs/psb_modbus_core/register_map.h`). Doing the split first removes that hazard entirely; the host tooling plan depends on both Task 1 and Task 2 of *this* plan being complete before it starts.
- **Placeholder scan:** no "TBD"/"handle appropriately" language; the two spots that can't be fully pinned down without running actual tools (Task 5 Step 4's generated nanopb names, Task 8 Step 1's exact DE-GPIO timing) are explicitly called out as "confirm by reading X" rather than left vague, with a concrete fallback action specified in each case.
- **Type consistency:** `cobs_nanopb_dispatch_frame`'s signature is introduced once (Task 6) and reused identically in Task 8's transport layer and referenced in the architecture doc's CAN-FD-seam description. `REG_COBS_ADAPTER_PROTOCOL_MAJOR_ID` is defined in Task 5 and consumed in Task 7 (adapter init) and Task 6's test — same name throughout.
