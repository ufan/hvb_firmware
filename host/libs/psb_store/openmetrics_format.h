#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "service_snapshot.h"

#include <cstdint>
#include <string>

namespace psb::store {

std::string formatOpenMetrics(const psb::svc::ServiceSnapshot& snap,
                              const InfluxSinkStatus& influx,
                              int64_t totalSamples,
                              int64_t dbSizeBytes);

} // namespace psb::store
