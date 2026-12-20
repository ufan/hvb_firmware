#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_client.h"
#include "operator_auth.h"

#include <optional>
#include <string>
#include <vector>

namespace psb::gateway {

using OperatorConfig = psb::svc::OperatorConfig;

struct GatewayConfig {
    std::string listenHost = "127.0.0.1";
    int listenPort = 8080;
    std::string serviceSocketPath = "/run/psb/psb-svc.sock";
    std::string upstreamTarget;
    std::string upstreamApiKey;
    bool upstreamUseTls = false;
    std::string upstreamTlsRootCerts;
    std::string upstreamTlsCert;
    std::string upstreamTlsKey;
    std::string staticRoot;
    std::vector<std::string> corsAllowOrigins;
    bool requireApiKey = true;
    std::string apiKey;
    bool allowWrites = false;
    bool allowSharedWriteLease = false;
    std::vector<OperatorConfig> operators;

    std::string effectiveUpstreamTarget() const {
        return !upstreamTarget.empty() ? upstreamTarget : serviceSocketPath;
    }

    psb::svc::OperatorAuthPolicy operatorAuthPolicy() const {
        psb::svc::OperatorAuthPolicy p;
        p.requireApiKey = requireApiKey;
        p.legacyApiKey = apiKey;
        p.legacyAllowWrites = allowWrites;
        p.operators = operators;
        return p;
    }

    psb::svc::GrpcClientOptions upstreamClientOptions() const {
        psb::svc::GrpcClientOptions opts;
        opts.target = effectiveUpstreamTarget();
        opts.apiKey = upstreamApiKey;
        opts.useTls = upstreamUseTls;
        opts.tlsRootCertsPem = upstreamTlsRootCerts;
        opts.tlsCertPem = upstreamTlsCert;
        opts.tlsKeyPem = upstreamTlsKey;
        return opts;
    }

    static GatewayConfig defaults();
    static std::optional<GatewayConfig> load(const std::string& path);
};

} // namespace psb::gateway
