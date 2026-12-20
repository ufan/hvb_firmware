#pragma once
#include "channel_live_layout.h"
#include "group_alias_status.h"
#include "tui_policy.h"
#include "widgets.h"
#include <functional>
#include <memory>
#include <string>

namespace psb::tui {

struct GroupMembership {
    bool grouped = false;
    std::string groupName;
    int groupIndex = -1;
    int memberIndex = -1;
    std::string alias;
};

using GetGroupMembership = std::function<GroupMembership(const std::string&, int)>;
using SaveGroupAlias = std::function<std::string(const std::string&, int, const std::string&)>;
using JumpToGroup = std::function<void(const std::string&, int)>;
using GetBoardNickname = std::function<std::string()>;

inline Component makeChannelTab(AppState& s, ConfigInputs& inputs, GetBoardNickname getBoardNickname,
                                int ch, GetGroupMembership getGroupMembership,
                                SaveGroupAlias saveGroupAlias, JumpToGroup jumpToGroup) {
    static const std::vector<std::string> kProtModes  = {"Disabled","FlagOnly","Apply-Action"};
    static const std::vector<std::string> kIActNames  = {"None","Dis-Graceful","Dis-Immed","ForceZero"};
    static const std::vector<OutputAction> kIActVals  = {
        OutputAction::None, OutputAction::DisableGraceful,
        OutputAction::DisableImmediate, OutputAction::ForceOutputZero
    };
    static const std::vector<std::string> kRecovNames = {"ManualLatch","AutoRetry","AutoDerate","NeverRetry"};

    // Narrow, action-specific refreshes — each re-reads only the Modbus
    // block the corresponding write actually touched (merging in place via
    // the reference-taking client methods, never a wholesale struct
    // replace), instead of one catch-all readChannelConfig() re-read of
    // everything after every click. See the identical pattern (with more
    // detail) in tab_monitor.h.
    auto refreshStatus = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
        }
    };
    auto refreshOutput = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelOutputBlock(ch, caps, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };
    auto refreshOutputEnabled = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelOutputEnabledBlock(ch, caps, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };
    auto refreshProtection = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelProtectionBlock(ch, caps, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };
    auto refreshRecovery = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelRecoveryBlock(ch, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };
    auto refreshDerate = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelDerateBlock(ch, caps, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };
    auto refreshFull = [&s, ch]() {
        uint16_t caps = 0;
        psb::ChannelInfo ci{};
        psb::ChannelConfig cc{};
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            caps = s.data.chInfo[ch].chCapFlags;
            ci = s.data.chInfo[ch];
            cc = s.data.chCfg[ch];
        }
        s.client.readChannelStatus(ch, caps, ci);
        s.client.readChannelConfig(ch, caps, cc);
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            s.data.chInfo[ch] = ci;
            s.data.chCfg[ch] = cc;
        }
        s.pendingSync.store(true, std::memory_order_release);
    };

    // ---- Output / Control ----
    auto onTarget = [&s, &inputs, refreshOutput, ch] {
        try {
            const double newV = std::stod(inputs.targetV[ch]);
            int16_t vExp = -3;
            uint16_t st = 0;
            double curRefV = 0.0;
            {
                std::lock_guard<std::mutex> lk(s.dataMutex);
                vExp = s.data.sysInfo.voltageUnitExp;
                st = s.data.chInfo[ch].status;
                curRefV = reg::voltageToV(s.data.chInfo[ch].operationalTargetVoltageRaw, vExp);
            }
            const auto raw = reg::voltageFromV(newV, vExp);
            auto doWrite = [&s, &inputs, refreshOutput, ch, raw] {
                postWrite(s, inputs, "Target V",
                    [&s, ch, raw] { return s.client.writeConfiguredTargetVoltage(ch, raw); }, refreshOutput);
            };
            const bool active = (st & (ChStatus::OUTPUT_ENABLE_ACTIVE | ChStatus::OUTPUT_DRIVE_NONZERO |
                                       ChStatus::RAMPING_ACTIVE)) != 0;
            if (active && std::abs(newV - curRefV) >= 50.0) {
                char detail[128];
                snprintf(detail, sizeof(detail),
                         "CH%d is energized (%.3f V). Confirm step jump to %.3f V (|dV| = %.3f V).",
                         ch, curRefV, newV, std::abs(newV - curRefV));
                confirmOrRunHvAction(
                    s, "Confirm HV Setpoint Jump", detail, doWrite,
                    [&s] {
                        s.pendingSync.store(true, std::memory_order_release);
                        s.screen.PostEvent(Event::Custom);
                    });
            } else {
                doWrite();
            }
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid voltage"); }
    };
    auto onRampUp = [&s, &inputs, refreshOutput, ch] {
        try {
            int16_t vExp = -3;
            {
                std::lock_guard<std::mutex> lk(s.dataMutex);
                vExp = s.data.sysInfo.voltageUnitExp;
            }
            const double stepV = std::stod(inputs.ruStep[ch]);
            const double ivS = std::stod(inputs.ruInt[ch]);
            if (stepV < 0.0 || ivS < 0.0) throw std::invalid_argument("negative ramp");
            auto stepRaw = static_cast<uint32_t>(std::max<int32_t>(0, reg::voltageFromV(stepV, vExp)));
            auto iv = reg::intervalFromS(ivS);
            postWrite(s, inputs, "Ramp Up",
                [&s, ch, stepRaw, iv] { return s.client.writeRampUp(ch, stepRaw, iv); }, refreshOutput);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid ramp value"); }
    };
    auto onRampDown = [&s, &inputs, refreshOutput, ch] {
        try {
            int16_t vExp = -3;
            {
                std::lock_guard<std::mutex> lk(s.dataMutex);
                vExp = s.data.sysInfo.voltageUnitExp;
            }
            const double stepV = std::stod(inputs.rdStep[ch]);
            const double ivS = std::stod(inputs.rdInt[ch]);
            if (stepV < 0.0 || ivS < 0.0) throw std::invalid_argument("negative ramp");
            auto stepRaw = static_cast<uint32_t>(std::max<int32_t>(0, reg::voltageFromV(stepV, vExp)));
            auto iv = reg::intervalFromS(ivS);
            postWrite(s, inputs, "Ramp Down",
                [&s, ch, stepRaw, iv] { return s.client.writeRampDown(ch, stepRaw, iv); }, refreshOutput);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid ramp value"); }
    };

    auto currentMembership = std::make_shared<GroupMembership>();
    auto groupAlias = std::make_shared<std::string>();
    auto lastMembershipKey = std::make_shared<std::string>();
    auto aliasInp = CommitInput(groupAlias.get(), "CH" + std::to_string(ch),
                                [&s, getBoardNickname, ch, groupAlias, currentMembership, saveGroupAlias] {
                                    if (!saveGroupAlias) return;
                                    std::string err = saveGroupAlias(getBoardNickname(), ch, *groupAlias);
                                    {
                                        std::lock_guard<std::mutex> lk(s.statusMutex);
                                        s.statusMsg = groupAliasSaveStatus(err);
                                    }
                                    if (!err.empty()) {
                                        *groupAlias = currentMembership->alias;
                                    }
                                });
    auto tgtInp    = CommitInput(&inputs.targetV[ch],   "+0.000", onTarget);
    auto ruStepInp = CommitInput(&inputs.ruStep[ch],    "0.000",  onRampUp);
    auto ruIntInp  = CommitInput(&inputs.ruInt[ch],     "0.0",    onRampUp);
    auto rdStepInp = CommitInput(&inputs.rdStep[ch],    "0.000",  onRampDown);
    auto rdIntInp  = CommitInput(&inputs.rdInt[ch],     "0.0",    onRampDown);

    // Fixed-voltage channel counterpart to tgtInp (CH_CAP_OUTPUT_ENABLE
    // without CH_CAP_RAW_OUTPUT_DRIVE — no DAC, no ramp, just on/off).
    auto onOutputEnabledCfg = [&s, &inputs, refreshOutputEnabled, ch] {
        bool on = inputs.outputEnabledIdx[ch] != 0;
        postWrite(s, inputs, "Output Enabled",
            [&s, ch, on] { return s.client.writeOutputEnabled(ch, on); }, refreshOutputEnabled);
    };
    auto outputEnabledCyc = InlineCycler({"Off", "On"}, &inputs.outputEnabledIdx[ch],
        onOutputEnabledCfg, /*autoCommit=*/true);

    auto bEnable  = ActionButton("Enable",    [&s, &inputs, refreshStatus, ch]{
        double tgtV = 0.0;
        {
            std::lock_guard<std::mutex> lk(s.dataMutex);
            tgtV = reg::voltageToV(s.data.chCfg[ch].configuredTargetVRaw, s.data.sysInfo.voltageUnitExp);
        }
        char detail[128];
        snprintf(detail, sizeof(detail), "Confirm enabling HV output on CH%d (target %.3f V).", ch, tgtV);
        confirmOrRunHvAction(s, "Confirm HV Output Enable", detail, [&s, &inputs, refreshStatus, ch] {
            postWrite(s, inputs, "Enable", [&s, ch]{ return s.client.sendOutputAction(ch, OutputAction::Enable); }, refreshStatus);
        });
    });
    auto bDisGra  = ActionButton("Disable",   [&s, &inputs, refreshStatus, ch]{
        postWrite(s, inputs, "Disable", [&s, ch]{ return s.client.sendOutputAction(ch, OutputAction::DisableGraceful); }, refreshStatus); });
    auto bKill    = ActionButton("Kill",      [&s, &inputs, refreshStatus, ch]{
        postWrite(s, inputs, "Kill", [&s, ch]{ return s.client.sendOutputAction(ch, OutputAction::DisableImmediate); }, refreshStatus); });

    // ---- Protection ----
    auto onIProt = [&s, &inputs, refreshProtection, ch] {
        try {
            auto mode   = static_cast<ProtectionMode>(inputs.iModeIdx[ch]);
            auto action = kIActVals.at(inputs.iActIdx[ch]);
            // Input is in the board's fixed display unit (currentUnitFor),
            // not plain amps — convert back before currentFromA, mirroring
            // the sync side in widgets.h.
            CurrentUnit iu = currentUnitFor(s.data.sysInfo.currentUnitExp);
            auto raw    = reg::currentFromA(std::stod(inputs.iThr[ch]) / iu.scale,
                                             s.data.sysInfo.currentUnitExp);
            postWrite(s, inputs, "I Limit",
                [&s, ch, mode, action, raw] { return s.client.writeCurrentProtection(ch, mode, action, raw); }, refreshProtection);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid I-limit value"); }
    };
    auto iModeC  = InlineCycler(kProtModes, &inputs.iModeIdx[ch], onIProt);
    auto iActC   = InlineCycler(kIActNames, &inputs.iActIdx[ch], onIProt);
    auto iThrInp = CommitInput(&inputs.iThr[ch], "0", onIProt);

    // ---- Recovery ----
    auto onRecov = [&s, &inputs, refreshRecovery, ch] {
        try {
            auto pol = static_cast<RecoveryPolicy>(inputs.recovIdx[ch]);
            int d = std::stoi(inputs.retryDelay[ch]), m = std::stoi(inputs.retryMax[ch]),
                w = std::stoi(inputs.retryWindow[ch]);
            postWrite(s, inputs, "Recovery",
                [&s, ch, pol, d, m, w] { return s.client.writeChannelRecovery(ch, pol, d, m, w); }, refreshRecovery);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid recovery value"); }
    };
    auto onDerate = [&s, &inputs, refreshDerate, ch] {
        try {
            int16_t vExp = -3;
            {
                std::lock_guard<std::mutex> lk(s.dataMutex);
                vExp = s.data.sysInfo.voltageUnitExp;
            }
            const int32_t rawSigned = reg::voltageFromV(std::stod(inputs.derateStep[ch]), vExp);
            if (rawSigned < 0) throw std::invalid_argument("negative derate step");
            const uint32_t step = static_cast<uint32_t>(rawSigned);
            postWrite(s, inputs, "Derate",
                [&s, ch, step] { return s.client.writeDerateStep(ch, step); }, refreshDerate);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid derate step"); }
    };
    auto onBand = [&s, &inputs, refreshRecovery, ch] {
        try {
            uint16_t pct = (uint16_t)std::stoul(inputs.iBand[ch]);
            postWrite(s, inputs, "SafeBand",
                [&s, ch, pct] { return s.client.writeChannelSafeBand(ch, pct); }, refreshRecovery);
        } catch (...) { publishActionStatus(s, psb::MessageSeverity::Error, "Error: invalid safe-band value"); }
    };
    auto recovC   = InlineCycler(kRecovNames, &inputs.recovIdx[ch], onRecov);
    auto delayInp = CommitInput(&inputs.retryDelay[ch],  "0",  onRecov);
    auto maxInp   = CommitInput(&inputs.retryMax[ch],    "3",  onRecov);
    auto winInp   = CommitInput(&inputs.retryWindow[ch], "60", onRecov);
    auto derInp   = CommitInput(&inputs.derateStep[ch],  "0",  onDerate);
    auto iBandInp = CommitInput(&inputs.iBand[ch],       "10", onBand);

    auto bClrAct  = ActionButton("ClrActive", [&s, &inputs, refreshStatus, ch]{
        postWrite(s, inputs, "ClrActive", [&s, ch]{ return s.client.sendChannelFaultCommand(ch, ChannelFaultCommand::ClearActiveFaultBlock); }, refreshStatus); });
    auto bClrHist = ActionButton("ClrHist",   [&s, &inputs, refreshStatus, ch]{
        postWrite(s, inputs, "ClrHist", [&s, ch]{ return s.client.sendChannelFaultCommand(ch, ChannelFaultCommand::ClearFaultHistory); }, refreshStatus); });

    // ---- Persistence ----
    auto bSave    = ActionButton("Save",    [&s, &inputs, refreshFull, ch]{
        saveChannelConfig(s, inputs, ch, refreshFull); });
    auto bLoad    = ActionButton("Load",    [&s, &inputs, refreshFull, ch]{
        postWrite(s, inputs, "Load", [&s, ch]{ return s.client.sendParamAction(ch, ParamAction::Load); }, refreshFull); });
    auto bFactory = ActionButton("Factory", [&s, &inputs, refreshFull, ch]{
        postWrite(s, inputs, "Factory", [&s, ch]{ return s.client.sendParamAction(ch, ParamAction::FactoryReset); }, refreshFull); });

    auto hasOutput = [&s, ch] {
        return !s.data.valid ||
               (s.data.chInfo[ch].chCapFlags & CH_CAP_OUTPUT_ENABLE) != 0;
    };
    auto hasDrive = [&s, ch] {
        return !s.data.valid ||
               (s.data.chInfo[ch].chCapFlags & CH_CAP_RAW_OUTPUT_DRIVE) != 0;
    };
    auto hasFixedOutputCfg = [&s, ch] {
        // CH_CAP_OUTPUT_ENABLE without CH_CAP_RAW_OUTPUT_DRIVE — a
        // switchable channel with no DAC (jw_lvb ch1-9), as opposed to a
        // locked always-on channel (jw_lvb ch0, neither capability).
        if (!s.data.valid) return false;
        uint16_t caps = s.data.chInfo[ch].chCapFlags;
        return (caps & CH_CAP_OUTPUT_ENABLE) != 0 && (caps & CH_CAP_RAW_OUTPUT_DRIVE) == 0;
    };
    auto hasProtection = [&s, ch] {
        return !s.data.valid ||
               hasProtectionPolicy(s.data.chInfo[ch].chCapFlags);
    };

    auto outputControls = Container::Horizontal({bEnable, bDisGra, bKill});
    auto visibleOutputControls = Maybe(outputControls, hasOutput);
    auto visibleTgtInp = Maybe(tgtInp, hasDrive);
    auto visibleRuRow = Maybe(Container::Horizontal({ruStepInp, ruIntInp}), hasDrive);
    auto visibleRdRow = Maybe(Container::Horizontal({rdStepInp, rdIntInp}), hasDrive);
    auto visibleOutputEnabledCyc = Maybe(outputEnabledCyc, hasFixedOutputCfg);
    auto protectionControls = Container::Vertical({
        iModeC, iActC, iThrInp, bClrAct, bClrHist,
    });
    auto visibleProtectionControls = Maybe(protectionControls, hasProtection);
    ButtonOption groupLinkOpt{};
    groupLinkOpt.transform = [currentMembership](const EntryState& es) -> Element {
        std::string alias = currentMembership->alias.empty()
            ? std::string("CH") : currentMembership->alias;
        std::string label = currentMembership->grouped
            ? currentMembership->groupName + "/" + alias
            : std::string("Group");
        auto e = text("[ " + label + " ]");
        if (es.focused) e = e | inverted;
        return e;
    };
    auto groupLinkBtn = Button("", [currentMembership, jumpToGroup] {
        if (currentMembership->grouped && jumpToGroup)
            jumpToGroup(currentMembership->groupName, currentMembership->memberIndex);
    }, groupLinkOpt);
    auto groupControls = Container::Horizontal({aliasInp, groupLinkBtn});
    auto visibleGroupControls = Maybe(groupControls, [currentMembership] {
        return currentMembership->grouped;
    });

    auto container = Container::Vertical({
        visibleOutputControls,
        visibleGroupControls,
        visibleTgtInp,
        visibleRuRow, visibleRdRow, visibleOutputEnabledCyc,
        visibleProtectionControls,
        recovC, delayInp, maxInp, winInp, derInp, iBandInp,
        bSave, bLoad, bFactory,
    });

    return Renderer(container, [=, &s, &inputs]() {
        if (s.data.valid && ch >= s.data.numChannels())
            return text(" CH" + std::to_string(ch) + " not present on this device ") | dim | center;

        if (s.data.valid && ch < s.data.numChannels() && !s.data.chDetailLoaded[ch]) {
            s.data.chDetailLoaded[ch] = true;
            std::function<void()> item = [&s, ch] {
                uint16_t caps = 0;
                psb::ChannelConfig cc{};
                {
                    std::lock_guard<std::mutex> lk(s.dataMutex);
                    caps = s.data.chInfo[ch].chCapFlags;
                    cc = s.data.chCfg[ch];
                }
                s.client.readChannelRecoveryBlock(ch, cc);
                s.client.readChannelDerateBlock(ch, caps, cc);
                {
                    std::lock_guard<std::mutex> lk(s.dataMutex);
                    s.data.chCfg[ch] = cc;
                }
                s.pendingSync.store(true, std::memory_order_release);
                s.screen.PostEvent(Event::Custom);
            };
            { std::lock_guard<std::mutex> lk(s.workMutex); s.workQueue.push(std::move(item)); }
            s.workCv.notify_one();
        }

        const uint16_t caps = s.data.valid ? s.data.chInfo[ch].chCapFlags : 0xFFFFu;
        const bool hasVolts = (caps & CH_CAP_VOLTAGE_MEASUREMENT) != 0;
        const bool hasCurr  = (caps & CH_CAP_CURRENT_MEASUREMENT) != 0;

        GroupMembership membership = getGroupMembership ? getGroupMembership(getBoardNickname(), ch)
                                                        : GroupMembership{};
        *currentMembership = membership;
        if (membership.grouped) {
            std::string membershipKey = membership.groupName + "/" + std::to_string(membership.memberIndex);
            syncGroupAliasInput(*groupAlias, *lastMembershipKey, true, membershipKey, membership.alias,
                                aliasInp->Focused());
        } else {
            syncGroupAliasInput(*groupAlias, *lastMembershipKey, false, "", "", aliasInp->Focused());
        }

        // LiveStatus panel (single row)
        Element liveBar = text(" Not connected ") | dim;
        if (s.data.valid) {
            const auto& ci = s.data.chInfo[ch];
            Elements liveParts;
            if (hasVolts) { liveParts.push_back(text("  Vop: ")); liveParts.push_back(text(fmtVoltage(ci.operationalTargetVoltageRaw, s.data.sysInfo.voltageUnitExp)) | bold); }
            if (hasVolts) { liveParts.push_back(text("   V: "));  liveParts.push_back(text(fmtVoltage(ci.voltageRaw, s.data.sysInfo.voltageUnitExp)) | bold); }
            if (hasCurr)  {
                // Fixed per-board unit (not fmtCurrentAuto's per-value
                // auto-ranging) so this always matches the Limit row's unit
                // below and Monitor's "I" column.
                CurrentUnit iu = currentUnitFor(s.data.sysInfo.currentUnitExp);
                liveParts.push_back(text("   I: "));
                liveParts.push_back(text(fmtCurrentBare(ci.currentRaw, s.data.sysInfo.currentUnitExp) +
                                          " " + iu.label) | bold);
            }
            liveParts.push_back(text("   Status: "));
            liveParts.push_back(text(channelStatusBadge(ci.status,
                (caps & CH_CAP_OUTPUT_ENABLE) != 0,
                (caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0)) | bold);
            liveParts.push_back(text("   Retries: "));
            liveParts.push_back(text(std::to_string(ci.retryCount)));
            liveBar = hbox(std::move(liveParts));
        }
        Elements livePanelParts;
        for (ChannelLiveSection section : channelLiveSections(membership.grouped)) {
            switch (section) {
            case ChannelLiveSection::Title:
                livePanelParts.push_back(text(" Live ") | bold | color(Color::Cyan));
                livePanelParts.push_back(separator());
                break;
            case ChannelLiveSection::Telemetry:
                livePanelParts.push_back(liveBar);
                break;
            case ChannelLiveSection::ControlActions:
                if (hasOutput()) {
                    livePanelParts.push_back(separator());
                    livePanelParts.push_back(text(channelLiveControlLabel()) | bold | color(Color::Cyan));
                    livePanelParts.push_back(visibleOutputControls->Render());
                }
                break;
            case ChannelLiveSection::Spacer:
                livePanelParts.push_back(filler());
                break;
            case ChannelLiveSection::GroupNameControls:
                livePanelParts.push_back(text(channelGroupAliasLabel()) | bold | color(Color::Cyan));
                livePanelParts.push_back(aliasInp->Render() | size(WIDTH, EQUAL, 14));
                livePanelParts.push_back(text(" "));
                livePanelParts.push_back(groupLinkBtn->Render());
                break;
            }
        }
        auto livePanel = hbox(std::move(livePanelParts));

        // Control panel
        Elements controlRows;
        if (hasDrive()) {
            auto fmtSlew = [](uint32_t stepRaw, uint16_t ivRaw, int16_t vExp) -> std::string {
                if (stepRaw == 0 || ivRaw == 0) return "instant";
                const double stepV = reg::voltageToV(static_cast<int32_t>(stepRaw), vExp);
                const double ivS = reg::intervalToS(ivRaw);
                if (ivS <= 0.0) return "instant";
                char buf[32];
                snprintf(buf, sizeof(buf), "%.2f V/s", stepV / ivS);
                return buf;
            };
            std::string ruSlewTxt = "instant";
            std::string rdSlewTxt = "instant";
            if (s.data.valid) {
                std::lock_guard<std::mutex> lk(s.dataMutex);
                const auto& cc = s.data.chCfg[ch];
                ruSlewTxt = fmtSlew(cc.rampUpStepRaw, cc.rampUpInterval, s.data.sysInfo.voltageUnitExp);
                rdSlewTxt = fmtSlew(cc.rampDownStepRaw, cc.rampDownInterval, s.data.sysInfo.voltageUnitExp);
            }
            controlRows.push_back(hbox({ text("Vset    : "), tgtInp->Render() | flex, text(" V") }));
            controlRows.push_back(hbox({ text("Ramp up : "), ruStepInp->Render() | flex, text(" V / "),
                                         ruIntInp->Render() | size(WIDTH, EQUAL, 6), text(" s ("),
                                         text(ruSlewTxt) | dim, text(")") }));
            controlRows.push_back(hbox({ text("Ramp dn : "), rdStepInp->Render() | flex, text(" V / "),
                                         rdIntInp->Render() | size(WIDTH, EQUAL, 6), text(" s ("),
                                         text(rdSlewTxt) | dim, text(")") }));
        } else if (hasFixedOutputCfg()) {
            controlRows.push_back(hbox({ text("Startup : "), outputEnabledCyc->Render() | flex,
                                         text(" (AUTOMATIC-mode desired state)") }));
        } else {
            controlRows.push_back(text(" fixed output, always on — no configurable setpoint ") | dim);
        }
        auto controlPanel = window(text(channelStartupPolicyPaneTitle()), vbox(std::move(controlRows)));

        // Protection panel
        Element protPanel = emptyElement();
        if (hasProtection()) {
            CurrentUnit iu = currentUnitFor(s.data.sysInfo.currentUnitExp);
            auto protectionSettings = vbox({
                hbox({ text("Limit  : "), iThrInp->Render() | flex, text(std::string(" ") + iu.label) }),
                hbox({ text("Mode   : "), iModeC->Render() | flex }),
                hbox({ text("Action : "), iActC->Render() | flex }),
            }) | flex;
            auto protectionActions = vbox({
                bClrAct->Render(),
                bClrHist->Render(),
            });
            protPanel = window(text(" Protection Policy "), hbox({
                protectionSettings,
                separator(),
                protectionActions,
            }));
        }

        // Recovery panel
        auto recovPanel = window(text(" Recovery Policy "), vbox({
            hbox({ text("Policy : "), recovC->Render() | flex }),
            hbox({ text("Max    : "), maxInp->Render() | flex,
                   text("  Win: "), winInp->Render() | flex, text(" s") }),
            hbox({ text("Delay  : "), delayInp->Render() | flex, text(" s") }),
            hbox({ text("Derate : "), derInp->Render() | flex, text(" V") }),
            hbox({ text("Band   : "), iBandInp->Render() | flex, text(" %") }),
        }));

        // Persistence / Setting panel
        auto persistPanel = window(text(" Setting "), vbox({
            hbox({ bSave->Render(), text("  "), bLoad->Render(), text("  "), bFactory->Render() }),
        }));

        auto leftColumn = vbox({
            controlPanel,
            protPanel,
        });
        auto rightColumn = vbox({
            recovPanel,
            persistPanel,
        });

        return vbox({
            emptyElement() | size(HEIGHT, EQUAL, 1),
            livePanel,
            emptyElement() | size(HEIGHT, EQUAL, 1),
            hbox({ leftColumn | flex, rightColumn | flex }),
            filler(),
        });
    });
}

} // namespace psb::tui
