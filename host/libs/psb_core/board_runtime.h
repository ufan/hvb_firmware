#pragma once

#include "psb_serial_bus.h"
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
class IModbusTransport;
class PsbBoardSession;
}

namespace psb::svc {

class BusScheduler;
enum class BusTaskPriority;

struct SharedSerialBus {
    std::string port;
    int baudRate = 115200;
    std::shared_ptr<psb::PsbSerialBus> bus = std::make_shared<psb::PsbSerialBus>();
    std::mutex mutex;
    int activeSessions = 0;
    std::shared_ptr<BusScheduler> scheduler;
};

using BoardEventSink = std::function<void(ServiceEventKind, const std::string&, const std::string&)>;
using BoardSampleSink = std::function<void(const BoardSnapshot&)>;

class BoardRuntimeIo {
public:
    virtual ~BoardRuntimeIo() = default;

    virtual bool connect(const TopologyBoardSnapshot& topology,
                         int timeoutMs,
                         BoardSnapshot& snapshot,
                         std::string& error) = 0;
    virtual bool poll(BoardSnapshot& snapshot, std::string& error, int timeoutMs) = 0;
    virtual bool refreshConfig(BoardSnapshot& snapshot, std::string& error) {
        (void)snapshot;
        (void)error;
        return true;
    }
    virtual bool writeOperatingMode(psb::OpMode mode, std::string& error) = 0;
    virtual bool setExtEnvPollInterval(uint16_t seconds, std::string& error) = 0;
    virtual bool writeConfiguredTargetVoltage(int channelIndex, int32_t raw, std::string& error) = 0;
    virtual bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) = 0;
    virtual bool sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command, std::string& error) = 0;
    virtual bool sendParamAction(int channelScope, psb::ParamAction action, std::string& error) = 0;
    virtual bool writeStartupChannelPolicy(uint16_t policy, std::string& error) {
        (void)policy;
        error = "startup channel policy write not supported";
        return false;
    }
    virtual bool writeRampConfig(int channelIndex,
                                 uint32_t upStepRaw,
                                 uint16_t upInterval,
                                 uint32_t downStepRaw,
                                 uint16_t downInterval,
                                 std::string& error) {
        (void)channelIndex;
        (void)upStepRaw;
        (void)upInterval;
        (void)downStepRaw;
        (void)downInterval;
        error = "ramp config write not supported";
        return false;
    }
    virtual bool writeCurrentProtection(int channelIndex,
                                        psb::ProtectionMode mode,
                                        psb::OutputAction action,
                                        int32_t thresholdRaw,
                                        uint16_t safeBandPct,
                                        uint32_t derateStepRaw,
                                        std::string& error) {
        (void)channelIndex;
        (void)mode;
        (void)action;
        (void)thresholdRaw;
        (void)safeBandPct;
        (void)derateStepRaw;
        error = "current protection write not supported";
        return false;
    }
    virtual bool writeChannelRecovery(int channelIndex,
                                      psb::RecoveryPolicy policy,
                                      uint16_t delay,
                                      uint16_t maxCount,
                                      uint16_t window,
                                      std::string& error) {
        (void)channelIndex;
        (void)policy;
        (void)delay;
        (void)maxCount;
        (void)window;
        error = "channel recovery write not supported";
        return false;
    }
    virtual void disconnect() = 0;
};

class BoardRuntime {
public:
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::shared_ptr<SharedSerialBus> sharedBus,
                 int pollFailureOfflineThreshold = 3);
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::shared_ptr<psb::PsbSerialBus> bus,
                 std::shared_ptr<std::mutex> busMutex,
                 int pollFailureOfflineThreshold = 3);
    BoardRuntime(TopologyBoardSnapshot topology,
                 std::unique_ptr<BoardRuntimeIo> io,
                 int pollFailureOfflineThreshold = 3);
    static std::unique_ptr<BoardRuntime> fromTransport(
        TopologyBoardSnapshot topology,
        std::shared_ptr<psb::IModbusTransport> transport,
        std::shared_ptr<std::mutex> busMutex = nullptr,
        int pollFailureOfflineThreshold = 3);
    ~BoardRuntime();

    std::string boardId() const;
    TopologyBoardSnapshot topology() const;
    BoardSnapshot snapshot() const;
    std::shared_ptr<const BoardSnapshot> snapshotPtr() const;
    void updateChannelAliases(const std::vector<std::string>& channelNames,
                              const std::string& busName = {});
    void rename(const std::string& nextBoardId,
                const std::vector<std::string>& channelNames,
                const std::string& busName = {});
    void markConnecting();
    void markOffline(std::string error);
    bool connect(int timeoutMs);
    bool attemptReconnect(int timeoutMs);
    void setEventSink(BoardEventSink sink);
    void setSampleSink(BoardSampleSink sink);
    void setScheduler(std::shared_ptr<BusScheduler> scheduler);
    std::shared_ptr<BusScheduler> scheduler() const;
    void startPolling(int pollIntervalMs);
    void pollOnce();
    bool setOperatingMode(psb::OpMode mode, std::string& error);
    bool setExtEnvPollInterval(uint16_t seconds, std::string& error);
    bool setConfiguredTargetVoltage(int channelIndex, int32_t raw, std::string& error);
    bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error);
    bool emergencyOutputOff(int channelIndex, bool immediate, std::string& error);
    bool sendChannelFaultCommand(int channelIndex, psb::ChannelFaultCommand command, std::string& error);
    bool sendParamAction(std::optional<int> channelIndex, psb::ParamAction action, std::string& error);
    bool setStartupChannelPolicy(uint16_t policy, std::string& error);
    bool setChannelRampConfig(int channelIndex,
                              uint32_t upStepRaw,
                              uint16_t upInterval,
                              uint32_t downStepRaw,
                              uint16_t downInterval,
                              std::string& error);
    bool setChannelCurrentProtection(int channelIndex,
                                     psb::ProtectionMode mode,
                                     psb::OutputAction action,
                                     int32_t thresholdRaw,
                                     uint16_t safeBandPct,
                                     uint32_t derateStepRaw,
                                     std::string& error);
    bool setChannelRecovery(int channelIndex,
                            psb::RecoveryPolicy policy,
                            uint16_t delay,
                            uint16_t maxCount,
                            uint16_t window,
                            std::string& error);
    void stop();

private:
    bool connectImpl(int timeoutMs);

    template <typename Fn>
    bool runOnBus(BusTaskPriority priority, Fn&& fn, std::string& error);

    template <typename Fn>
    void mutateSnapshotLocked(Fn&& fn);

    TopologyBoardSnapshot m_topology;
    std::weak_ptr<BusScheduler> m_scheduler;
    std::unique_ptr<BoardRuntimeIo> m_io;
    std::mutex m_commandMutex;
    std::mutex m_pollThreadMutex;
    mutable std::mutex m_mutex;
    std::shared_ptr<const BoardSnapshot> m_snapshotPtr;
    std::thread m_pollThread;
    std::atomic<bool> m_polling{false};
    BoardEventSink m_eventSink;
    BoardSampleSink m_sampleSink;
    int m_pollFailureOfflineThreshold = 3;
    int m_consecutivePollFailures = 0;
};

} // namespace psb::svc
