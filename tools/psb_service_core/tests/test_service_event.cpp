#include "service_event.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>

TEST_CASE("EventRing - append assigns monotonic sequence", "[service_event]") {
    psb::svc::EventRing ring(10);

    const auto a = ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "started");
    const auto b = ring.append(psb::svc::ServiceEventKind::TopologyLoaded, "topology", "loaded");

    CHECK(a.sequence == 1);
    CHECK(b.sequence == 2);
    CHECK(ring.latestSequence() == 2);
}

TEST_CASE("EventRing - replay after sequence returns later records", "[service_event]") {
    psb::svc::EventRing ring(10);
    ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "started");
    ring.append(psb::svc::ServiceEventKind::BoardOnline, "board1", "online");

    auto replay = ring.replayAfter(1);

    REQUIRE(replay.status == psb::svc::EventReplayStatus::Ok);
    REQUIRE(replay.events.size() == 1);
    CHECK(replay.events[0].sequence == 2);
    CHECK(replay.events[0].source == "board1");
}

TEST_CASE("EventRing - bounded retention reports out of range", "[service_event]") {
    psb::svc::EventRing ring(2);
    ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "1");
    ring.append(psb::svc::ServiceEventKind::BoardOnline, "board1", "2");
    ring.append(psb::svc::ServiceEventKind::BoardOffline, "board1", "3");

    auto replay = ring.replayAfter(0);

    CHECK(ring.oldestSequence() == 2);
    CHECK(replay.status == psb::svc::EventReplayStatus::OutOfRange);
    CHECK(replay.events.empty());
}

TEST_CASE("EventRing - waitForEventsAfter wakes immediately on append and stop", "[service_event]") {
    psb::svc::EventRing ring(16);
    ring.append(psb::svc::ServiceEventKind::ServiceStarted, "svc", "boot");

    std::thread producer([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        ring.append(psb::svc::ServiceEventKind::BoardOnline, "hv1", "online");
    });

    const auto start = std::chrono::steady_clock::now();
    const auto replay = ring.waitForEventsAfter(1, std::chrono::milliseconds(2000));
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
            .count();
    producer.join();

    REQUIRE(replay.status == psb::svc::EventReplayStatus::Ok);
    REQUIRE(replay.events.size() == 1);
    CHECK(replay.events[0].sequence == 2);
    CHECK(elapsedMs < 500);

    std::atomic<bool> stopping{false};
    std::thread stopper([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        stopping.store(true);
        ring.notifyAll();
    });

    const auto stopStart = std::chrono::steady_clock::now();
    const auto emptyReplay = ring.waitForEventsAfter(
        2, std::chrono::milliseconds(2000), [&]() { return stopping.load(); });
    const auto stopElapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopStart)
            .count();
    stopper.join();

    CHECK(emptyReplay.status == psb::svc::EventReplayStatus::Ok);
    CHECK(emptyReplay.events.empty());
    CHECK(stopElapsedMs < 500);
}
