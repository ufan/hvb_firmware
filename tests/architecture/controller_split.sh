#!/bin/sh
# SPDX-License-Identifier: Apache-2.0

set -eu

repo_root="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"

prod_main="$repo_root/applications/psb_controller/src/main.c"
sim_main="$repo_root/demos/modbus_sim/src/main.c"
production_roots="$repo_root/include $repo_root/lib $repo_root/applications $repo_root/demos"

test -f "$sim_main"
test -f "$repo_root/demos/modbus_sim/CMakeLists.txt"
test -f "$repo_root/demos/modbus_sim/prj.conf"

if rg -n "sys_rand32_get|gen_noise|CONFIG_TEST_RANDOM_GENERATOR|CONFIG_TIMER_RANDOM_GENERATOR" \
	"$prod_main" "$repo_root/applications/psb_controller/prj.conf"; then
	echo "production psb_controller must not contain simulation random/noise support" >&2
	exit 1
fi

rg -n "sys_rand32_get|gen_noise|domain_tick" "$sim_main" >/dev/null

if rg -n "vc_dispatch|vc_query|struct vc_cmd|vc_cmd_" $production_roots \
	--glob '*.[ch]'; then
	echo "frontends must use the Register Catalog, not the removed VC facade" >&2
	exit 1
fi

rg -n "depends on MODBUS && VC_RUNTIME && VC_CHANNEL_CONTROLLER" \
	"$repo_root/lib/modbus_adapter/Kconfig" >/dev/null

# Host Four-Tier architecture boundary guards (ADR 010)
for obsolete_dir in \
	host/libs/psb_modbus_core \
	host/libs/psb_service_core \
	host/services/psb_monitor \
	host/factory/psb_cal \
	tools/psb_web_demo \
	host/apps; do
	if [ -e "$repo_root/$obsolete_dir" ]; then
		echo "obsolete retired path must not exist: $obsolete_dir" >&2
		exit 1
	fi
done

if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*([<"](grpcpp|drogon|trantor|sqlite3|webkit2|Q)|[<"][^>"]*WebView2)' \
	"$repo_root/host/libs/psb_core" --glob '*.{h,cpp}'; then
	echo "host/libs/psb_core must not include gRPC, Drogon/Trantor, SQLite3, WebView, or Qt headers" >&2
	exit 1
fi

if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](drogon|trantor|grpcpp|json/)' \
	"$repo_root/host/libs/psb_store" --glob '*.{h,cpp}'; then
	echo "host/libs/psb_store must remain free of Drogon/Trantor, gRPC, and jsoncpp headers" >&2
	exit 1
fi

if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](drogon|trantor|grpcpp|webkit2)' \
	"$repo_root/host/libs/psb_ui_api" --glob '*.{h,cpp}'; then
	echo "host/libs/psb_ui_api must remain free of Drogon/Trantor, gRPC, and WebKit2 headers" >&2
	exit 1
fi

if rg -n 'Psb::Calibration|psb_calibration|calibration_math\.h|calibration_safety\.h' \
	"$repo_root/host/desktop" \
	"$repo_root/host/services" \
	"$repo_root/host/libs/psb_core" \
	"$repo_root/host/libs/psb_store" \
	"$repo_root/host/libs/psb_ui_api"; then
	echo "Psb::Calibration must only be referenced by Tier 1 host/factory" >&2
	exit 1
fi

if rg -n 'Psb::ServiceGrpc|psb_service_grpc|grpcpp|Drogon|drogon' \
	"$repo_root/host/desktop"; then
	echo "host/desktop must not depend on gRPC or Drogon" >&2
	exit 1
fi

if rg -n 'Psb::Store|telemetry_store\.h|sqlite3' \
	"$repo_root/host/desktop/psb_tui"; then
	echo "host/desktop/psb_tui must not depend on Psb::Store or sqlite3" >&2
	exit 1
fi

if rg -n 'psb_demo_cli|psb_factory_tui|psb_demo_tui|psb-cal([^i]|$)|psb_cal([^i]|$)' \
	"$repo_root/host/CMakeLists.txt" \
	"$repo_root/check.sh" \
	"$repo_root/host/factory/CMakeLists.txt" \
	"$repo_root/host/factory/psb_calib/CMakeLists.txt" \
	"$repo_root/host/desktop/psb_tui/CMakeLists.txt" \
	"$repo_root/host/package_release.sh"; then
	echo "retired legacy binary aliases must not remain in host build/packaging files" >&2
	exit 1
fi

# Psb::Sdk v2.0 header & dependency purity guards
if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](reg_store/|env_monitor/|dt-bindings/|Modbus|toml|sqlite3|grpcpp|drogon|json/)' \
	"$repo_root/host/libs/psb_core/include/psb/sdk_version.h" \
	"$repo_root/host/libs/psb_core/include/psb/error.h" \
	"$repo_root/host/libs/psb_core/include/psb/enums.h" \
	"$repo_root/host/libs/psb_core/include/psb/types_si.h" \
	"$repo_root/host/libs/psb_core/include/psb/psb_board.h" \
	"$repo_root/host/libs/psb_core/include/psb/psb.h" \
	"$repo_root/host/libs/psb_core/include/psb/transport/modbus_transport.h"; then
	echo "Psb::Sdk public headers must remain pure C++17 STL with zero firmware/third-party deps" >&2
	exit 1
fi

if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"].*libmodbus_transport\.h' \
	"$repo_root/host/libs/psb_core/include/psb/psb.h"; then
	echo "psb.h umbrella header must not auto-include optional libmodbus_transport.h" >&2
	exit 1
fi

if rg -n '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](psb_serial_bus\.h|Modbus)' \
	"$repo_root/host/libs/psb_core/psb_board_session.cpp"; then
	echo "psb_board_session.cpp must stay decoupled from PsbSerialBus and ModbusLib" >&2
	exit 1
fi

# Prevent duplicate Python Modbus calibration implementations from returning
if rg -n 'minimalmodbus|EXT_CAL_UNLOCK|CH_OUTPUT_CAL_K' \
	"$repo_root/tools/factory/06_self_cal" \
	"$repo_root/tools/factory/07_instrumental_cal" \
	--glob '!**/tests/**' --glob '*.py'; then
	echo "tools/factory calibration scripts must remain thin wrappers around psb-calib --headless" >&2
	exit 1
fi
