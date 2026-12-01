# Drogon Gateway Login Session Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the proof `cpp-httplib` gateway with Drogon and make the browser experience login-first with hidden write lease management.

**Architecture:** Keep `psb-svc` and `psb_service_core` as the server-side owner of write leases. Replace only the `psb-gateway` HTTP adapter with Drogon routes, preserving existing JSON helpers and public API paths. Update the static browser app so the user enters a password, logs in once, and the app acquires/renews/releases the write lease without exposing lease controls.

**Tech Stack:** C++17, Drogon, gRPC client, existing `psb_service_core` lease API, static HTML/CSS/JavaScript.

---

## File Map

- `tools/CMakeLists.txt`: fetch Drogon when service tools are built and remove `cpp-httplib`.
- `tools/psb_gateway/CMakeLists.txt`: link `psb_gateway_core` against `Drogon::Drogon`.
- `tools/psb_gateway/gateway_server.h`: remove `httplib` declarations and keep only transport-neutral helpers plus `GatewayServer`.
- `tools/psb_gateway/gateway_server.cpp`: replace `httplib` server setup with Drogon route handlers.
- `tools/psb_gateway/static/index.html`: replace visible API key and lease controls with password login and automatic lease handling.
- `tools/psb_gateway/tests/test_gateway_server.cpp`: keep helper tests transport-neutral.

## Tasks

- [x] **Task 1: Dependency migration**
  - Add Drogon FetchContent in `tools/CMakeLists.txt` under `BUILD_SERVICE`.
  - Remove `cpp-httplib` FetchContent.
  - Link `psb_gateway_core` with `Drogon::Drogon`.

- [x] **Task 2: Server adapter migration**
  - Replace `httplib::Server` with Drogon global app lifecycle in `GatewayServer`.
  - Preserve `/`, `/index.html`, `/api/health`, `/api/topology`, `/api/snapshot`, `/api/events`, `/api/events/stream`, `/api/me`, `/api/write-lease`, write lease POST endpoints, board connect/reconnect/disconnect, and channel output endpoints.
  - Preserve `X-PSB-API-Key` for API clients.
  - Preserve calibration rejection and unsupported write behavior.

- [x] **Task 3: Browser login session UX**
  - Rename the visible credential field to password.
  - Make Enter/Login validate `/api/me`, acquire write lease, then start snapshot/event refresh.
  - Auto-renew the lease while logged in.
  - Hide acquire/renew/release controls from normal users.
  - Attach `expectedLeaseId` automatically to write actions.
  - Logout releases the lease when possible and clears in-memory session state.

- [x] **Task 4: Verification**
  - Build `psb_gateway_tests` and `psb-gateway`.
  - Run `psb_gateway_tests`.
  - Rebuild on Firefly.
  - Relaunch `psb-svc` and `psb-gateway` with `/home/firefly/.psb_demo_app/topology.toml` and verify `/api/health`, `/api/me`, login lease acquire, and snapshot from `http://192.168.101.31:18080`.

  Result:
  - Local `psb_gateway_tests` passed with 143 assertions in 29 test cases.
  - Local `psb-gateway` built against Drogon.
  - Firefly `psb-gateway` rebuilt against Drogon after installing `uuid-dev` and seeding Jsoncpp/Drogon sources for disconnected FetchContent.
  - Firefly live gateway relaunched on `0.0.0.0:18080` with `psb-svc` still owning `/dev/ttyS4`.
  - Firefly smoke verified `/api/health`, `/api/me`, page login markers, calibration JSON 501, write lease acquire, renew, release, and final lease-free state.
