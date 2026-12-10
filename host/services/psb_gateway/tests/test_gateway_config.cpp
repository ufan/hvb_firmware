#include "gateway_config.h"
#include "test_temp_dir.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

namespace {
std::string tempPath(const std::string& name) {
    return psb::test::tempPath(name);
}
} // namespace

TEST_CASE("GatewayConfig - defaults are local and read-only", "[gateway_config]") {
    const auto cfg = psb::gateway::GatewayConfig::defaults();
    CHECK(cfg.listenHost == "127.0.0.1");
    CHECK(cfg.listenPort == 8080);
    CHECK(cfg.serviceSocketPath == "/run/psb/psb-svc.sock");
    CHECK(cfg.requireApiKey == true);
    CHECK(cfg.allowWrites == false);
    CHECK(cfg.allowSharedWriteLease == false);
    CHECK(cfg.operators.empty());
}

TEST_CASE("GatewayConfig - loads toml", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_config.toml");
    {
        std::ofstream file(path);
        file << "listen_host = \"0.0.0.0\"\n";
        file << "listen_port = 18080\n";
        file << "service_socket_path = \"/run/psb/hv/psb-svc.sock\"\n";
        file << "require_api_key = false\n";
    }

    const auto loaded = psb::gateway::GatewayConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->listenHost == "0.0.0.0");
    CHECK(loaded->listenPort == 18080);
    CHECK(loaded->serviceSocketPath == "/run/psb/hv/psb-svc.sock");
    CHECK(loaded->requireApiKey == false);
    CHECK(loaded->allowWrites == false);
}

TEST_CASE("GatewayConfig - loads operator table with hashed keys", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_config.toml");
    {
        std::ofstream file(path);
        file << "api_key = \"legacy\"\n";
        file << "allow_shared_write_lease = true\n";
        file << "[[operator]]\n";
        file << "id = \"bench-operator\"\n";
        file << "display_name = \"Bench Operator\"\n";
        file << "api_key_hash = \"sha256:2bb80d537b1da3e38bd30361aa855686bde0ba4f332a7e6f0b7c731856d87862\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\"]\n";
    }

    const auto loaded = psb::gateway::GatewayConfig::load(path);

    REQUIRE(loaded.has_value());
    CHECK(loaded->apiKey == "legacy");
    CHECK(loaded->allowSharedWriteLease == true);
    REQUIRE(loaded->operators.size() == 1);
    CHECK(loaded->operators[0].id == "bench-operator");
    CHECK(loaded->operators[0].displayName == "Bench Operator");
    CHECK(loaded->operators[0].apiKey.empty());
    CHECK(loaded->operators[0].apiKeyHash == "sha256:2bb80d537b1da3e38bd30361aa855686bde0ba4f332a7e6f0b7c731856d87862");
    CHECK(loaded->operators[0].credentialType == "individual");
    REQUIRE(loaded->operators[0].roles.size() == 1);
    CHECK(loaded->operators[0].roles[0] == "operator");
}

TEST_CASE("GatewayConfig - rejects operator with raw and hashed api keys", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_both_keys.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"bench\"\n";
        file << "display_name = \"Bench\"\n";
        file << "api_key = \"secret\"\n";
        file << "api_key_hash = \"sha256:2bb80d537b1da3e38bd30361aa855686bde0ba4f332a7e6f0b7c731856d87862\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - rejects duplicate operator ids", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_duplicate_ids.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"bench\"\n";
        file << "display_name = \"Bench A\"\n";
        file << "api_key = \"secret-a\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\"]\n";
        file << "[[operator]]\n";
        file << "id = \"bench\"\n";
        file << "display_name = \"Bench B\"\n";
        file << "api_key = \"secret-b\"\n";
        file << "credential_type = \"shared\"\n";
        file << "roles = [\"viewer\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - rejects non-table operator entries", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_non_table.toml");
    {
        std::ofstream file(path);
        file << "operator = [\"bench\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - rejects unknown operator roles", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_unknown_role.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"bench\"\n";
        file << "display_name = \"Bench\"\n";
        file << "api_key = \"secret\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"superuser\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - rejects operator without credential type", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_operator_missing_credential_type.toml");
    {
        std::ofstream file(path);
        file << "[[operator]]\n";
        file << "id = \"bench\"\n";
        file << "display_name = \"Bench\"\n";
        file << "api_key = \"secret\"\n";
        file << "roles = [\"operator\"]\n";
    }

    CHECK_FALSE(psb::gateway::GatewayConfig::load(path).has_value());
}

TEST_CASE("GatewayConfig - loads [listen], [upstream], and [auth] sections", "[gateway_config]") {
    const auto path = tempPath("psb_gateway_sections_config.toml");
    {
        std::ofstream file(path);
        file << "[listen]\n";
        file << "host = \"0.0.0.0\"\n";
        file << "port = 9090\n";
        file << "static_dir = \"/srv/psb/web\"\n\n";
        file << "[upstream]\n";
        file << "target = \"10.0.0.5:50051\"\n";
        file << "api_key = \"svc-secret\"\n";
        file << "use_tls = true\n";
        file << "tls_root_certs = \"/etc/psb/ca.crt\"\n\n";
        file << "[auth]\n";
        file << "require_api_key = true\n";
        file << "allow_writes = true\n";
        file << "allow_shared_write_lease = true\n";
        file << "[[auth.operators]]\n";
        file << "id = \"op1\"\n";
        file << "display_name = \"Op One\"\n";
        file << "api_key = \"op1-secret\"\n";
        file << "credential_type = \"individual\"\n";
        file << "roles = [\"operator\", \"admin\"]\n";
    }

    const auto loaded = psb::gateway::GatewayConfig::load(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded->listenHost == "0.0.0.0");
    CHECK(loaded->listenPort == 9090);
    CHECK(loaded->staticRoot == "/srv/psb/web");
    CHECK(loaded->effectiveUpstreamTarget() == "10.0.0.5:50051");
    CHECK(loaded->upstreamApiKey == "svc-secret");
    CHECK(loaded->upstreamUseTls);
    CHECK(loaded->upstreamTlsRootCerts == "/etc/psb/ca.crt");
    CHECK(loaded->requireApiKey);
    CHECK(loaded->allowWrites);
    CHECK(loaded->allowSharedWriteLease);
    REQUIRE(loaded->operators.size() == 1);
    CHECK(loaded->operators[0].id == "op1");
    CHECK(loaded->upstreamClientOptions().apiKey == "svc-secret");
}
