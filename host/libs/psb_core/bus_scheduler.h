#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace psb::svc {

class BoardRuntime;

enum class BusTaskPriority {
    Emergency = 0, // P0: Emergency HV/LV shutoff (preempts commands & polls)
    Command   = 1, // P1: Operator commands, connect, serial bus scan
    Poll      = 2, // P2: Periodic telemetry polling & backoff reconnect
};

class BusScheduler {
public:
    struct BoardPolicy {
        int pollIntervalMs = 1000;
        int connectTimeoutMs = 3000;
        int backoffInitialMs = 1000;
        int backoffMaxMs = 5000;
    };

    using OfflineTransitionCallback = std::function<void(const std::string& boardId, const std::string& error)>;
    using OnlineRecoveryCallback = std::function<void(const std::string& boardId)>;
    using SampleCallback = std::function<void()>;

    BusScheduler() = default;
    ~BusScheduler();

    BusScheduler(const BusScheduler&) = delete;
    BusScheduler& operator=(const BusScheduler&) = delete;

    void start();
    void stop();
    bool isRunning() const;
    bool isOnWorkerThread() const;

    template <typename Fn>
    auto submit(BusTaskPriority prio, Fn&& fn) -> std::future<decltype(fn())> {
        using Ret = decltype(fn());
        auto task = std::make_shared<std::packaged_task<Ret()>>(std::forward<Fn>(fn));
        auto fut = task->get_future();

        if (isOnWorkerThread()) {
            (*task)();
            return fut;
        }

        enqueueTask(prio, [task]() { (*task)(); });
        return fut;
    }

    // Registers a board for steady-clock periodic polling & exponential-backoff auto-reconnect.
    // The caller retains lifetime responsibility and MUST call unregisterBoard() before destroying `board`.
    void registerBoard(BoardRuntime* board,
                       const BoardPolicy& policy,
                       bool initiallyOnline,
                       OnlineRecoveryCallback onOnline = {});
    void unregisterBoard(BoardRuntime* board);
    void requestImmediateReconnectCheck(BoardRuntime* board);

private:
    struct BoardEntry {
        BoardRuntime* board = nullptr;
        BoardPolicy policy{};
        std::chrono::steady_clock::time_point nextDueAt{};
        int reconnectAttempt = 0;
        bool removed = false;
        OnlineRecoveryCallback onOnline;
    };

    void enqueueTask(BusTaskPriority prio, std::function<void()> fn);
    void workerLoop();
    static std::chrono::milliseconds computeBackoff(int attempt, int initialMs, int maxMs);

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_running = false;
    bool m_stopRequested = false;
    std::thread m_worker;
    std::thread::id m_workerThreadId{};

    std::deque<std::function<void()>> m_emergencyQueue;
    std::deque<std::function<void()>> m_commandQueue;
    std::deque<std::function<void()>> m_pollQueue;

    std::vector<std::shared_ptr<BoardEntry>> m_boards;
    BoardRuntime* m_activeTickBoard = nullptr;
};

} // namespace psb::svc
