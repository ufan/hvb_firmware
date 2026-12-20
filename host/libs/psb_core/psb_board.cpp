// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "psb/psb_board.h"

#include "board_catalog.h"
#include "channel_policy.h"
#include "psb/transport/modbus_transport.h"
#include "psb_board_session.h"
#include "register_map.h"
#include "types.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace psb {

namespace {

BoardInfoSi makeBoardInfoSi(int slaveId, const SystemInfo& sys) {
    BoardInfoSi info;
    info.slaveId = slaveId;
    info.protocolMajor = sys.protoMajor;
    info.protocolMinor = sys.protoMinor;
    info.variantId = sys.variantId;
    info.variantName = catalog::variantName(sys.variantId);
    info.hwRevision = sys.boardHwRevision;
    info.hwRevisionLabel = catalog::hwRevisionLabel(sys.boardHwRevision);
    info.fwVersionPacked = sys.fwVersion;
    info.fwVersionString = reg::formatFwVersion(sys.fwVersion);
    info.supportedChannels = sys.supportedChannels;
    info.activeChannelMask = sys.activeChMask;
    info.sysCapFlags = sys.sysCapFlags;
    info.supportsAutomaticMode = (sys.sysCapFlags & SysCap::AUTOMATIC_MODE) != 0;
    info.supportsOnboardEnvSensor = (sys.sysCapFlags & SysCap::ENV_SENSOR) != 0;
    info.supportsCalibrationMode = (sys.sysCapFlags & SysCap::CALIBRATION_MODE) != 0;
    info.supportsExtEnvSensor = sys.hasExtEnvSensor();
    info.activeOpMode = sys.activeOpMode;
    info.uptimeSec = sys.uptimeSec;
    info.sysStatus = sys.sysStatus;
    info.faultCause = sys.faultCause;
    info.voltageUnitExp = sys.voltageUnitExp;
    info.currentUnitExp = sys.currentUnitExp;
    return info;
}

EnvironmentSi makeEnvironmentSi(const SystemInfo& sys) {
    EnvironmentSi env;
    if ((sys.sysCapFlags & SysCap::ENV_SENSOR) != 0) {
        if (isExtEnvTempValid(sys.boardTempRaw)) {
            env.onboardTempC = static_cast<double>(sys.boardTempRaw) * 0.1;
        }
        if (isExtEnvHumidityValid(sys.boardHumidityRaw)) {
            env.onboardHumidityPct = static_cast<double>(sys.boardHumidityRaw) * 0.1;
        }
    }
    env.hasExtSensor = sys.hasExtEnvSensor();
    env.extDataValid = sys.hasExtEnvValidData();
    env.extStatusFlags = sys.extEnvStatus;
    env.extPollIntervalSec = sys.extEnvPollIntervalSec;
    env.extTempC = sys.extEnvTempC();
    env.extHumidityPct = sys.extEnvHumidityPct();
    env.extPressureHpa = sys.extEnvPressureHpa();
    return env;
}

ChannelStatusSi makeChannelStatusSi(int channelIndex,
                                    uint16_t caps,
                                    const ChannelInfo& raw,
                                    int16_t voltageUnitExp,
                                    int16_t currentUnitExp) {
    ChannelStatusSi st;
    st.channelIndex = channelIndex;
    st.capabilityFlags = caps;
    st.hasOutputEnable = (caps & CH_CAP_OUTPUT_ENABLE) != 0;
    st.hasAdjustableVoltage = (caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0;
    st.hasVoltageMeasurement = ChannelPolicy::supportsMeasuredVoltage(caps);
    st.hasCurrentMeasurement = ChannelPolicy::supportsMeasuredCurrent(caps);
    st.outputEnableActive = (raw.status & ChStatus::OUTPUT_ENABLE_ACTIVE) != 0;
    st.outputDriveNonzero = (raw.status & ChStatus::OUTPUT_DRIVE_NONZERO) != 0;
    st.isOutputOn = channelIsOn(st.hasOutputEnable, st.hasAdjustableVoltage,
                                st.outputEnableActive, st.outputDriveNonzero);
    st.rampingActive = (raw.status & ChStatus::RAMPING_ACTIVE) != 0;
    st.activeFault = (raw.status & ChStatus::ACTIVE_FAULT) != 0;
    st.faultHistory = (raw.status & ChStatus::FAULT_HISTORY) != 0;
    st.cooldownActive = (raw.status & ChStatus::COOLDOWN_ACTIVE) != 0;
    st.measurementStale = (raw.status & ChStatus::MEASUREMENT_STALE) != 0;
    st.statusFlags = raw.status;
    st.activeFaultFlags = raw.activeFault;
    st.faultHistoryFlags = raw.faultHistory;
    st.retryCount = raw.retryCount;
    st.cooldownRemainingSec = raw.cooldownSec;
    st.lastFaultTimestampSec = raw.lastFaultTimestamp;
    st.operationalTargetVoltageV = reg::voltageToV(raw.operationalTargetVoltageRaw, voltageUnitExp);
    st.measuredVoltageV = st.hasVoltageMeasurement
        ? reg::voltageToV(raw.voltageRaw, voltageUnitExp)
        : 0.0;
    st.measuredCurrentA = st.hasCurrentMeasurement
        ? reg::currentToA(raw.currentRaw, currentUnitExp)
        : 0.0;
    if (st.hasVoltageMeasurement && raw.hasRawAdcVoltage) {
        st.rawAdcVoltage = raw.rawAdcVoltage;
    }
    if (st.hasCurrentMeasurement && raw.hasRawAdcCurrent) {
        st.rawAdcCurrent = raw.rawAdcCurrent;
    }
    return st;
}

uint32_t unsignedRawFromDouble(double value, int16_t unitExp, bool& ok) {
    if (!std::isfinite(value) || value < 0.0) {
        ok = false;
        return 0;
    }
    const double scaled = value / std::pow(10.0, unitExp);
    if (!std::isfinite(scaled) || scaled > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint32_t>(std::llround(scaled));
}

bool signedFitsInt32(double value, int16_t unitExp) {
    if (!std::isfinite(value)) {
        return false;
    }
    const double scaled = value / std::pow(10.0, unitExp);
    return std::isfinite(scaled) &&
           scaled >= static_cast<double>(std::numeric_limits<int32_t>::min()) &&
           scaled <= static_cast<double>(std::numeric_limits<int32_t>::max());
}

} // namespace

struct PsbBoard::Impl {
    std::unique_ptr<PsbBoardSession> session;
    SystemInfo sysInfo;
    std::vector<uint16_t> channelCaps;
    bool initialized = false;

    SdkResult ensureConnected() const {
        if (!session || !session->isConnected()) {
            return SdkResult::failure(SdkErrorCode::NotConnected, "board not connected");
        }
        return SdkResult::success();
    }

    SdkResult ensureOperationalWrite() const {
        auto r = ensureConnected();
        if (!r) {
            return r;
        }
        if (sysInfo.activeOpMode == OpMode::Calibration) {
            return SdkResult::failure(SdkErrorCode::CalibrationModeBlocked,
                                      "board is in Calibration mode; operational writes are blocked");
        }
        return SdkResult::success();
    }

    SdkResult validateChannel(int channel) const {
        if (channel < 0 || channel >= static_cast<int>(channelCaps.size())) {
            return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                      "channel index out of range: " + std::to_string(channel));
        }
        return SdkResult::success();
    }

    SdkResult sessionFailure(const char* fallback) const {
        const std::string msg = session ? session->lastError() : std::string{};
        return SdkResult::failure(SdkErrorCode::TransportIoError,
                                  msg.empty() ? std::string(fallback) : msg);
    }
};

PsbBoard::PsbBoard(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
PsbBoard::~PsbBoard() = default;
PsbBoard::PsbBoard(PsbBoard&&) noexcept = default;
PsbBoard& PsbBoard::operator=(PsbBoard&&) noexcept = default;

std::unique_ptr<PsbBoard> PsbBoard::fromModbus(std::shared_ptr<IModbusTransport> transport,
                                               int slaveId) {
    auto impl = std::make_unique<Impl>();
    impl->session = std::make_unique<PsbBoardSession>(std::move(transport), slaveId);
    return std::unique_ptr<PsbBoard>(new PsbBoard(std::move(impl)));
}

SdkResult PsbBoard::connectAndVerify(int timeoutMs) {
    if (!m_impl->session) {
        return SdkResult::failure(SdkErrorCode::NotConnected, "null board session");
    }
    if (!m_impl->session->verifyProtocol(timeoutMs)) {
        const std::string err = m_impl->session->lastError();
        if (err.find("incompatible") != std::string::npos ||
            err.find("unexpected protocol") != std::string::npos) {
            return SdkResult::failure(SdkErrorCode::ProtocolMismatch, err);
        }
        return SdkResult::failure(SdkErrorCode::TransportIoError,
                                  err.empty() ? "protocol verification failed" : err);
    }

    SystemInfo sysInfo;
    if (!m_impl->session->readSystemInfoChecked(sysInfo, timeoutMs)) {
        return m_impl->sessionFailure("failed to read system info");
    }

    const int nCh = std::max(0, sysInfo.supportedChannels);
    std::vector<uint16_t> caps(static_cast<size_t>(nCh), 0);
    for (int ch = 0; ch < nCh; ++ch) {
        if (!m_impl->session->readChannelCapabilities(ch, caps[static_cast<size_t>(ch)], timeoutMs)) {
            return m_impl->sessionFailure("failed to read channel capabilities");
        }
    }

    m_impl->sysInfo = sysInfo;
    m_impl->channelCaps = std::move(caps);
    m_impl->initialized = true;

    if (sysInfo.activeOpMode == OpMode::Calibration) {
        return SdkResult::failure(SdkErrorCode::CalibrationModeBlocked,
                                  "board is currently in Calibration mode");
    }
    return SdkResult::success();
}

void PsbBoard::disconnect() {
    if (m_impl->session) {
        m_impl->session->disconnect();
    }
    m_impl->sysInfo = SystemInfo{};
    m_impl->channelCaps.clear();
    m_impl->initialized = false;
}

bool PsbBoard::isConnected() const {
    return m_impl->session && m_impl->session->isConnected();
}

int PsbBoard::slaveId() const {
    return m_impl->session ? m_impl->session->slaveId() : -1;
}

SdkResult PsbBoard::poll(BoardPollSi& out, int timeoutMs) {
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    if (!m_impl->initialized) {
        SystemInfo sysInfo;
        if (!m_impl->session->readSystemInfoChecked(sysInfo, timeoutMs)) {
            return m_impl->sessionFailure("failed to read system info");
        }
        const int nCh = std::max(0, sysInfo.supportedChannels);
        std::vector<uint16_t> caps(static_cast<size_t>(nCh), 0);
        for (int ch = 0; ch < nCh; ++ch) {
            if (!m_impl->session->readChannelCapabilities(ch, caps[static_cast<size_t>(ch)], timeoutMs)) {
                return m_impl->sessionFailure("failed to read channel capabilities");
            }
        }
        m_impl->sysInfo = sysInfo;
        m_impl->channelCaps = std::move(caps);
        m_impl->initialized = true;
    } else if (!m_impl->session->readSystemStatus(m_impl->sysInfo, timeoutMs)) {
        return m_impl->sessionFailure("failed to read system status");
    }

    BoardPollSi staged;
    staged.board = makeBoardInfoSi(m_impl->session->slaveId(), m_impl->sysInfo);
    staged.environment = makeEnvironmentSi(m_impl->sysInfo);
    staged.channels.reserve(m_impl->channelCaps.size());

    for (size_t i = 0; i < m_impl->channelCaps.size(); ++i) {
        ChannelInfo chInfo;
        if (!m_impl->session->readChannelStatus(static_cast<int>(i),
                                                m_impl->channelCaps[i],
                                                chInfo,
                                                timeoutMs)) {
            return m_impl->sessionFailure("failed to read channel status");
        }
        staged.channels.push_back(makeChannelStatusSi(static_cast<int>(i),
                                                      m_impl->channelCaps[i],
                                                      chInfo,
                                                      m_impl->sysInfo.voltageUnitExp,
                                                      m_impl->sysInfo.currentUnitExp));
    }

    out = std::move(staged);
    return SdkResult::success();
}

SdkResult PsbBoard::readBoardInfo(BoardInfoSi& out, int timeoutMs) {
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    SystemInfo sysInfo;
    if (!m_impl->session->readSystemInfoChecked(sysInfo, timeoutMs)) {
        return m_impl->sessionFailure("failed to read system info");
    }
    m_impl->sysInfo = sysInfo;
    out = makeBoardInfoSi(m_impl->session->slaveId(), m_impl->sysInfo);
    return SdkResult::success();
}

SdkResult PsbBoard::readEnvironment(EnvironmentSi& out, int timeoutMs) {
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    if (!m_impl->initialized) {
        if (!m_impl->session->readSystemInfoChecked(m_impl->sysInfo, timeoutMs)) {
            return m_impl->sessionFailure("failed to read system info");
        }
    } else if (!m_impl->session->readSystemStatus(m_impl->sysInfo, timeoutMs)) {
        return m_impl->sessionFailure("failed to read environment status");
    }
    out = makeEnvironmentSi(m_impl->sysInfo);
    return SdkResult::success();
}

SdkResult PsbBoard::readChannelStatus(int channel, ChannelStatusSi& out, int timeoutMs) {
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    ChannelInfo raw;
    if (!m_impl->session->readChannelStatus(channel, caps, raw, timeoutMs)) {
        return m_impl->sessionFailure("failed to read channel status");
    }
    out = makeChannelStatusSi(channel, caps, raw,
                              m_impl->sysInfo.voltageUnitExp,
                              m_impl->sysInfo.currentUnitExp);
    return SdkResult::success();
}

SdkResult PsbBoard::readChannelConfig(int channel, ChannelConfigSi& out) {
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    ChannelConfig raw;
    if (!m_impl->session->readChannelConfigChecked(channel, caps, raw)) {
        return m_impl->sessionFailure("failed to read channel config");
    }
    const int16_t vExp = m_impl->sysInfo.voltageUnitExp;
    const int16_t iExp = m_impl->sysInfo.currentUnitExp;
    ChannelConfigSi cfg;
    cfg.configuredTargetVoltageV = ChannelPolicy::supportsTargetVoltageConfig(caps)
        ? reg::voltageToV(raw.configuredTargetVRaw, vExp)
        : 0.0;
    cfg.startupOutputEnabled = raw.outputEnabledCfg;
    cfg.rampUpStepV = ChannelPolicy::supportsTargetVoltageConfig(caps)
        ? reg::voltageToV(static_cast<int32_t>(raw.rampUpStepRaw), vExp)
        : 0.0;
    cfg.rampUpIntervalSec = raw.rampUpInterval;
    cfg.rampDownStepV = ChannelPolicy::supportsTargetVoltageConfig(caps)
        ? reg::voltageToV(static_cast<int32_t>(raw.rampDownStepRaw), vExp)
        : 0.0;
    cfg.rampDownIntervalSec = raw.rampDownInterval;
    cfg.currentProtectionMode = raw.iProtMode;
    cfg.currentProtectionAction = raw.iProtOutputAction;
    cfg.currentLimitThresholdA = ChannelPolicy::supportsCurrentProtection(caps)
        ? reg::currentToA(raw.iLimitThresholdRaw, iExp)
        : 0.0;
    cfg.currentSafeBandPct = raw.currentSafeBandPct;
    cfg.autoDerateStepV = ChannelPolicy::supportsAutoDerate(caps)
        ? reg::voltageToV(static_cast<int32_t>(raw.derateStepRaw), vExp)
        : 0.0;
    cfg.recoveryPolicy = raw.recoveryPolicyMode;
    cfg.autoRetryDelaySec = raw.autoRetryDelay;
    cfg.autoRetryMaxCount = raw.autoRetryMaxCount;
    cfg.autoRetryWindowSec = raw.autoRetryWindow;
    out = cfg;
    return SdkResult::success();
}

SdkResult PsbBoard::setOperatingMode(OpMode mode) {
    if (mode == OpMode::Calibration) {
        return SdkResult::failure(SdkErrorCode::CalibrationModeBlocked,
                                  "entering Calibration mode is blocked in operational PsbBoard API");
    }
    if (mode != OpMode::Normal && mode != OpMode::Automatic) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument, "invalid operating mode");
    }
    if (auto r = m_impl->ensureConnected(); !r) {
        return r;
    }
    if (m_impl->sysInfo.activeOpMode == OpMode::Calibration) {
        return SdkResult::failure(SdkErrorCode::CalibrationModeBlocked,
                                  "board is in Calibration mode; use calibration tool to exit");
    }
    if (mode == OpMode::Automatic && (m_impl->sysInfo.sysCapFlags & SysCap::AUTOMATIC_MODE) == 0) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "board does not support Automatic mode");
    }
    if (!m_impl->session->writeOperatingMode(mode)) {
        return m_impl->sessionFailure("failed to write operating mode");
    }
    m_impl->sysInfo.activeOpMode = mode;
    return SdkResult::success();
}

SdkResult PsbBoard::setTargetVoltageV(int channel, double volts) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    if (!ChannelPolicy::supportsTargetVoltageConfig(caps)) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "channel does not support adjustable target voltage");
    }
    if (!signedFitsInt32(volts, m_impl->sysInfo.voltageUnitExp)) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                  "target voltage out of representable register range");
    }
    const int32_t raw = reg::voltageFromV(volts, m_impl->sysInfo.voltageUnitExp);
    if (!m_impl->session->writeConfiguredTargetVoltage(channel, raw)) {
        return m_impl->sessionFailure("failed to write target voltage");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::enableOutput(int channel) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    if ((caps & CH_CAP_OUTPUT_ENABLE) == 0) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "channel does not support output enable");
    }
    if (!m_impl->session->sendOutputAction(channel, OutputAction::Enable)) {
        return m_impl->sessionFailure("failed to enable output");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::disableOutput(int channel, bool immediate) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const OutputAction action = immediate ? OutputAction::DisableImmediate : OutputAction::DisableGraceful;
    if (!m_impl->session->sendOutputAction(channel, action)) {
        return m_impl->sessionFailure("failed to disable output");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::emergencyShutdownChannel(int channel) {
    return disableOutput(channel, true);
}

SdkResult PsbBoard::emergencyShutdownBoard() {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    SdkResult firstError;
    for (size_t i = 0; i < m_impl->channelCaps.size(); ++i) {
        if (!m_impl->session->sendOutputAction(static_cast<int>(i), OutputAction::DisableImmediate)) {
            if (firstError.ok()) {
                firstError = m_impl->sessionFailure("failed to emergency-disable channel");
            }
        }
    }
    return firstError;
}

SdkResult PsbBoard::clearChannelFaults(int channel, bool clearHistory) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const ChannelFaultCommand cmd = clearHistory
        ? ChannelFaultCommand::ClearFaultHistory
        : ChannelFaultCommand::ClearActiveFaultBlock;
    if (!m_impl->session->sendChannelFaultCommand(channel, cmd)) {
        return m_impl->sessionFailure("failed to send fault command");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::setRampConfig(int channel,
                                  double upStepV, uint16_t upIntervalSec,
                                  double downStepV, uint16_t downIntervalSec) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    if (!ChannelPolicy::supportsTargetVoltageConfig(caps)) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "channel does not support ramp configuration");
    }
    bool upOk = false;
    bool downOk = false;
    const uint32_t upRaw = unsignedRawFromDouble(upStepV, m_impl->sysInfo.voltageUnitExp, upOk);
    const uint32_t downRaw = unsignedRawFromDouble(downStepV, m_impl->sysInfo.voltageUnitExp, downOk);
    if (!upOk || !downOk) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                  "ramp step voltage must be finite, non-negative, and in register range");
    }
    if (!m_impl->session->writeRampUp(channel, upRaw, upIntervalSec)) {
        return m_impl->sessionFailure("failed to write ramp up config");
    }
    if (!m_impl->session->writeRampDown(channel, downRaw, downIntervalSec)) {
        return m_impl->sessionFailure("failed to write ramp down config");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::setOvercurrentProtection(int channel,
                                             ProtectionMode mode,
                                             OutputAction action,
                                             double thresholdA,
                                             uint16_t safeBandPct,
                                             double autoDerateStepV) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    const uint16_t caps = m_impl->channelCaps[static_cast<size_t>(channel)];
    if (!ChannelPolicy::supportsCurrentProtection(caps)) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "channel does not support current protection");
    }
    if (!isValidOutputAction(action, ActionContext::Protection)) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                  "invalid output action for protection context");
    }
    if (!signedFitsInt32(thresholdA, m_impl->sysInfo.currentUnitExp)) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                  "current threshold out of representable register range");
    }
    const int32_t thresholdRaw = reg::currentFromA(thresholdA, m_impl->sysInfo.currentUnitExp);
    if (!m_impl->session->writeCurrentProtection(channel, mode, action, thresholdRaw)) {
        return m_impl->sessionFailure("failed to write current protection");
    }
    if (!m_impl->session->writeChannelSafeBand(channel, safeBandPct)) {
        return m_impl->sessionFailure("failed to write current safe band");
    }
    if (ChannelPolicy::supportsAutoDerate(caps)) {
        bool derateOk = false;
        const uint32_t derateRaw = unsignedRawFromDouble(autoDerateStepV,
                                                         m_impl->sysInfo.voltageUnitExp,
                                                         derateOk);
        if (!derateOk) {
            return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                      "auto-derate step voltage must be finite, non-negative, and in range");
        }
        if (!m_impl->session->writeDerateStep(channel, derateRaw)) {
            return m_impl->sessionFailure("failed to write auto-derate step");
        }
    }
    return SdkResult::success();
}

SdkResult PsbBoard::setRecoveryConfig(int channel,
                                      RecoveryPolicy policy,
                                      uint16_t retryDelaySec,
                                      uint16_t maxRetries,
                                      uint16_t windowSec) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (auto r = m_impl->validateChannel(channel); !r) {
        return r;
    }
    if (!m_impl->session->writeChannelRecovery(channel, policy, retryDelaySec, maxRetries, windowSec)) {
        return m_impl->sessionFailure("failed to write recovery config");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::setExtEnvPollIntervalSec(uint16_t seconds) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (!m_impl->sysInfo.hasExtEnvSensor()) {
        return SdkResult::failure(SdkErrorCode::UnsupportedCapability,
                                  "board does not expose an external environment sensor");
    }
    if (seconds > EXT_ENV_POLL_INTERVAL_MAX_SEC) {
        return SdkResult::failure(SdkErrorCode::InvalidArgument,
                                  "external env poll interval exceeds maximum");
    }
    if (!m_impl->session->setExtEnvPollInterval(seconds)) {
        return m_impl->sessionFailure("failed to write external env poll interval");
    }
    m_impl->sysInfo.extEnvPollIntervalSec = seconds;
    return SdkResult::success();
}

SdkResult PsbBoard::saveParameters(std::optional<int> channel) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (channel.has_value()) {
        if (auto r = m_impl->validateChannel(*channel); !r) {
            return r;
        }
    }
    const int scope = channel.value_or(-1);
    if (!m_impl->session->sendParamAction(scope, ParamAction::Save)) {
        return m_impl->sessionFailure("failed to save parameters");
    }
    return SdkResult::success();
}

SdkResult PsbBoard::reloadParameters(std::optional<int> channel) {
    if (auto r = m_impl->ensureOperationalWrite(); !r) {
        return r;
    }
    if (channel.has_value()) {
        if (auto r = m_impl->validateChannel(*channel); !r) {
            return r;
        }
    }
    const int scope = channel.value_or(-1);
    if (!m_impl->session->sendParamAction(scope, ParamAction::Load)) {
        return m_impl->sessionFailure("failed to reload parameters");
    }
    return SdkResult::success();
}

PsbBoardSession& PsbBoard::session() noexcept {
    return *m_impl->session;
}

const PsbBoardSession& PsbBoard::session() const noexcept {
    return *m_impl->session;
}

} // namespace psb
