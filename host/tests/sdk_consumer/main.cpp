// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "service_runtime.h"
#include "telemetry_store.h"
#include "topology_config.h"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: psb_sdk_consumer <topology-path>\n";
        return 1;
    }

    psb::store::TelemetryStore store;
    std::string err;
    if (!store.open(":memory:", err)) {
        std::cerr << "Failed to open in-memory TelemetryStore: " << err << "\n";
        return 2;
    }

    const std::string toml = R"TOML(
[[bus]]
name = "bench"
port = "/dev/does-not-exist"
baud_rate = 115200

[[bus.board]]
nickname = "board1"
slave_id = 1
)TOML";

    auto parsed = psb::TopologyConfig::parseToml(toml, &err);
    if (!parsed.has_value()) {
        std::cerr << "TopologyConfig::parseToml failed: " << err << "\n";
        return 3;
    }

    const std::string topoPath = argv[1];
    if (!parsed->save(topoPath)) {
        std::cerr << "Failed to write topology file: " << topoPath << "\n";
        return 4;
    }

    auto cfg = psb::svc::ServiceConfig::defaults();
    cfg.topologyPath = topoPath;
    auto runtime = psb::svc::ServiceRuntime::create(cfg);
    if (!runtime.has_value()) {
        std::cerr << "ServiceRuntime::create failed\n";
        return 5;
    }

    const auto snap = (*runtime)->snapshot();
    if (snap.boards.size() != 1 || snap.boards[0].boardId != "board1") {
        std::cerr << "Unexpected board snapshot count or id\n";
        return 6;
    }

    if (!store.recordSnapshot(snap, 1000)) {
        std::cerr << "TelemetryStore::recordSnapshot failed\n";
        return 7;
    }

    return 0;
}
