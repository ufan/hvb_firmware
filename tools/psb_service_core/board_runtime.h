#pragma once

#include "service_event.h"
#include "service_snapshot.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace psb {
class PsbBoardSession;
class PsbSerialBus;
}

namespace psb::svc {

using BoardEventSink = std::function<void(ServiceEventKind, const std::string&, const std::string&)>;

class BoardRuntimeIo {
public:
    virtual ~BoardRuntimeIo() = default;

    virtual bool connect(const TopologyBoardSnapshot& topology,
                         int timeoutMs,
                         BoardSnapshot& snapshot,
                         std::string& error) = 0;
    virtual bool poll(BoardSnapshot& snapshot, std::string& error, int timeoutMs) = 0;
    virtual bool writeOperatingMode(psb::OpMode mode, std::string& error) = 0;
    virtual bool setExtEnvPollInterval(uint16_t seconds, std::string& error) = 0;
    virtual bool writeConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error) = 0;
    virtual bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) = 0;
    virtual bool sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command, std::string& error) = 0;
    virtual bool sendParamAction(int channelScope, psb::ParamAction action, std::string& error) = 0;
    virtual void disconnect() = 0;
};

class BoardRuntime {
public:
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::shared_ptr<psb::PsbSerialBus> bus,
                 std::shared_ptr<std::mutex> busMutex,
                 int pollFailureOfflineThreshold = 3);
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::unique_ptr<BoardRuntimeIo> io,
                 int pollFailureOfflineThreshold = 3);
    ~BoardRuntime();

    std::string boardId() const;
    BoardSnapshot snapshot() const;
    void markConnecting();
    void markOffline(std::string error);
    bool connect(int timeoutMs);
    void setEventSink(BoardEventSink sink);
    void startPolling(int pollIntervalMs);
    void pollOnce();
    bool setOperatingMode(psb::OpMode mode, std::string& error);
    bool setExtEnvPollInterval(uint16_t seconds, std::string& error);
    bool setConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error);
    bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error);
    bool sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command, std::string& error);
    bool sendParamAction(std::optional<int> channelIndex, psb::ParamAction action, std::string& error);
    void stop();

private:
    TopologyBoardSnapshot m_topology;
    std::unique_ptr<BoardRuntimeIo> m_io;
    std::mutex m_commandMutex;
    mutable std::mutex m_mutex;
    BoardSnapshot m_snapshot;
    std::thread m_pollThread;
    std::atomic<bool> m_polling{false};
    BoardEventSink m_eventSink;
    int m_pollFailureOfflineThreshold = 3;
    int m_consecutivePollFailures = 0;
};

} // namespace psb::svc
