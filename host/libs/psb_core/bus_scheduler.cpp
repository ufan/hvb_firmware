// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "bus_scheduler.h"
#include "board_runtime.h"

#include <algorithm>
#include <limits>

namespace psb::svc {

BusScheduler::~BusScheduler() {
    stop();
}

void BusScheduler::start() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running) {
        return;
    }
    m_stopRequested = false;
    m_running = true;
    m_worker = std::thread([this]() {
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            m_workerThreadId = std::this_thread::get_id();
        }
        workerLoop();
    });
}

void BusScheduler::stop() {
    std::thread workerToJoin;
    std::deque<std::function<void()>> pendingEmergency;
    std::deque<std::function<void()>> pendingCommands;
    std::deque<std::function<void()>> pendingPolls;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running && !m_worker.joinable()) {
            return;
        }
        m_stopRequested = true;
        m_running = false;
        m_boards.clear();
        m_cv.notify_all();
        if (m_worker.joinable() && std::this_thread::get_id() != m_workerThreadId) {
            workerToJoin = std::move(m_worker);
        }
    }
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
    // Drain any unexecuted queued tasks cleanly so packaged_task futures break with broken_promise
    // (or complete before caller hangs).
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        pendingEmergency.swap(m_emergencyQueue);
        pendingCommands.swap(m_commandQueue);
        pendingPolls.swap(m_pollQueue);
    }
}

bool BusScheduler::isRunning() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_running && !m_stopRequested;
}

bool BusScheduler::isOnWorkerThread() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_running && std::this_thread::get_id() == m_workerThreadId;
}

void BusScheduler::enqueueTask(BusTaskPriority prio, std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running || m_stopRequested) {
            // Execute inline cleanly if scheduler isn't running so callers never deadlock.
            // Release lock first below.
        } else {
            switch (prio) {
            case BusTaskPriority::Emergency:
                m_emergencyQueue.push_back(std::move(fn));
                break;
            case BusTaskPriority::Command:
                m_commandQueue.push_back(std::move(fn));
                break;
            case BusTaskPriority::Poll:
                m_pollQueue.push_back(std::move(fn));
                break;
            }
            m_cv.notify_all();
            return;
        }
    }
    if (fn) {
        fn();
    }
}

std::chrono::milliseconds BusScheduler::computeBackoff(int attempt, int initialMs, int maxMs) {
    const int base = std::max(10, initialMs);
    const int cap = std::max(base, maxMs);
    int64_t val = base;
    const int shifts = std::clamp(attempt, 0, 16);
    for (int i = 0; i < shifts; ++i) {
        if (val >= cap) {
            val = cap;
            break;
        }
        val *= 2;
    }
    return std::chrono::milliseconds(std::min<int64_t>(val, cap));
}

void BusScheduler::registerBoard(BoardRuntime* board,
                                 const BoardPolicy& policy,
                                 bool initiallyOnline,
                                 OnlineRecoveryCallback onOnline) {
    if (!board) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    for (auto& existing : m_boards) {
        if (existing->board == board && !existing->removed) {
            existing->policy = policy;
            existing->policy.pollIntervalMs = std::max(50, policy.pollIntervalMs);
            existing->onOnline = std::move(onOnline);
            existing->reconnectAttempt = 0;
            existing->nextDueAt = now + std::chrono::milliseconds(
                                          initiallyOnline ? existing->policy.pollIntervalMs
                                                          : existing->policy.backoffInitialMs);
            m_cv.notify_all();
            return;
        }
    }

    auto entry = std::make_shared<BoardEntry>();
    entry->board = board;
    entry->policy = policy;
    entry->policy.pollIntervalMs = std::max(50, policy.pollIntervalMs);
    entry->onOnline = std::move(onOnline);
    entry->nextDueAt = now + std::chrono::milliseconds(
                                 initiallyOnline ? entry->policy.pollIntervalMs
                                                 : entry->policy.backoffInitialMs);
    m_boards.push_back(std::move(entry));
    m_cv.notify_all();
}

void BusScheduler::unregisterBoard(BoardRuntime* board) {
    if (!board) {
        return;
    }
    std::unique_lock<std::mutex> lock(m_mutex);
    for (auto it = m_boards.begin(); it != m_boards.end();) {
        if ((*it)->board == board) {
            (*it)->removed = true;
            it = m_boards.erase(it);
        } else {
            ++it;
        }
    }
    if (std::this_thread::get_id() != m_workerThreadId) {
        m_cv.wait(lock, [this, board]() { return m_activeTickBoard != board; });
    }
}

void BusScheduler::requestImmediateReconnectCheck(BoardRuntime* board) {
    if (!board) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::steady_clock::now();
    for (auto& entry : m_boards) {
        if (entry->board == board && !entry->removed) {
            entry->reconnectAttempt = 0;
            entry->nextDueAt = now + std::chrono::milliseconds(entry->policy.backoffInitialMs);
            m_cv.notify_all();
            break;
        }
    }
}

void BusScheduler::workerLoop() {
    while (true) {
        std::function<void()> nextTask;
        std::shared_ptr<BoardEntry> dueBoard;

        {
            std::unique_lock<std::mutex> lock(m_mutex);
            while (true) {
                if (m_stopRequested) {
                    return;
                }

                if (!m_emergencyQueue.empty()) {
                    nextTask = std::move(m_emergencyQueue.front());
                    m_emergencyQueue.pop_front();
                    break;
                }
                if (!m_commandQueue.empty()) {
                    nextTask = std::move(m_commandQueue.front());
                    m_commandQueue.pop_front();
                    break;
                }
                if (!m_pollQueue.empty()) {
                    nextTask = std::move(m_pollQueue.front());
                    m_pollQueue.pop_front();
                    break;
                }

                const auto now = std::chrono::steady_clock::now();
                auto earliestDue = std::chrono::steady_clock::time_point::max();
                std::shared_ptr<BoardEntry> candidate;
                for (const auto& entry : m_boards) {
                    if (entry->removed || !entry->board) {
                        continue;
                    }
                    if (entry->nextDueAt <= now &&
                        (!candidate || entry->nextDueAt < candidate->nextDueAt)) {
                        candidate = entry;
                    }
                    if (entry->nextDueAt < earliestDue) {
                        earliestDue = entry->nextDueAt;
                    }
                }

                if (candidate) {
                    dueBoard = candidate;
                    m_activeTickBoard = candidate->board;
                    break;
                }

                if (earliestDue == std::chrono::steady_clock::time_point::max()) {
                    m_cv.wait(lock);
                } else {
                    m_cv.wait_until(lock, earliestDue);
                }
            }
        }

        if (nextTask) {
            nextTask();
            continue;
        }

        if (dueBoard && dueBoard->board) {
            BoardRuntime* board = dueBoard->board;
            const auto snap = board->snapshot();
            const auto tickStart = std::chrono::steady_clock::now();

            if (snap.state == BoardConnectionState::Online) {
                board->pollOnce();
                const auto afterSnap = board->snapshot();
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!dueBoard->removed) {
                    if (afterSnap.state == BoardConnectionState::Online) {
                        dueBoard->reconnectAttempt = 0;
                        // Steady-clock cadence anchored on tickStart prevents cumulative drift while
                        // clamping to steady_clock::now() if an I/O call exceeded the poll interval.
                        const auto target = tickStart + std::chrono::milliseconds(dueBoard->policy.pollIntervalMs);
                        const auto now = std::chrono::steady_clock::now();
                        dueBoard->nextDueAt = std::max(now, target);
                    } else {
                        dueBoard->reconnectAttempt = 0;
                        dueBoard->nextDueAt = std::chrono::steady_clock::now() +
                                              computeBackoff(0, dueBoard->policy.backoffInitialMs,
                                                             dueBoard->policy.backoffMaxMs);
                    }
                }
            } else if (snap.state == BoardConnectionState::Offline) {
                const bool reconnected = board->attemptReconnect(dueBoard->policy.connectTimeoutMs);
                if (reconnected && dueBoard->onOnline) {
                    dueBoard->onOnline(snap.boardId);
                }
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!dueBoard->removed) {
                    if (reconnected) {
                        dueBoard->reconnectAttempt = 0;
                        dueBoard->nextDueAt = std::chrono::steady_clock::now() +
                                              std::chrono::milliseconds(dueBoard->policy.pollIntervalMs);
                    } else {
                        const int attempt = dueBoard->reconnectAttempt++;
                        dueBoard->nextDueAt = std::chrono::steady_clock::now() +
                                              computeBackoff(attempt, dueBoard->policy.backoffInitialMs,
                                                             dueBoard->policy.backoffMaxMs);
                    }
                }
            } else {
                // Currently connecting; check back shortly.
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!dueBoard->removed) {
                    dueBoard->nextDueAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                }
            }

            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_activeTickBoard = nullptr;
                m_cv.notify_all();
            }
        }
    }
}

} // namespace psb::svc
