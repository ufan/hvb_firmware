#pragma once

#include "board_session.h"
#include "tab_monitor.h"
#include "tab_channel.h"
#include "tui_policy.h"
#include "tui_style.h"
#include "modbus_settings.h"
#include "register_map.h"
#include "board_catalog.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace psb::tui {

using namespace ftxui;

inline const std::vector<std::string> kOpModes  = {"Normal", "Automatic"};
inline const std::vector<std::string> kStartPol = {"Load NVS Config", "Factory Default"};
inline const std::vector<std::string> kBaudNames = {"115200", "9600", "19200", "38400"};
inline constexpr int kBoardMenuNicknameMinWidth = 10;
inline constexpr int kBoardMenuNicknameMaxWidth = 24;
using SaveBoardName = std::function<std::string(const std::string&, const std::string&)>;

struct BoardMenuIdentityLabels {
    std::string boardName;
    std::string channelVariant;
};

struct BoardStatusLine {
    std::string text;
    bool isError = false;
};

inline BoardStatusLine boardStatusLine(const psb::MessageRecord& record) {
    return {record.text,
            record.severity == psb::MessageSeverity::Error ||
            record.severity == psb::MessageSeverity::Warning};
}

inline void publishBoardStatus(BoardSession& board,
                               psb::MessageSeverity severity,
                               const std::string& text) {
    uint64_t action = board.messages.beginAction("board");
    board.messages.publish(action, severity, "board", text);
    { std::lock_guard<std::mutex> lk(board.statusMutex); board.statusMsg.clear(); }
}

enum class BoardMenuActionSlot {
    ConnectToggle,
    Remove,
};

inline BoardMenuIdentityLabels boardMenuIdentityLabels(const BoardSession& board) {
    BoardMenuIdentityLabels labels;
    labels.boardName = board.nickname;
    labels.channelVariant = "-- --";
    if (board.connected.load() && board.data.valid.load()) {
        const auto& si = board.data.sysInfo;
        labels.channelVariant = std::to_string(board.data.numChannels()) +
                                " Ch @ " + catalog::variantName(si.variantId);
    }
    return labels;
}

inline std::string boardNameSaveStatus(const std::string& err) {
    return err.empty() ? "OK: board renamed" : "Error: " + err;
}

inline int boardMenuNicknameInputWidth(const std::string& name) {
    return std::clamp(static_cast<int>(name.size()) + 4,
                      kBoardMenuNicknameMinWidth,
                      kBoardMenuNicknameMaxWidth);
}

inline Component BoardMenuNicknameInput(std::string* value,
                                        const std::string& placeholder,
                                        std::function<void()> onCommit) {
    InputOption option;
    option.transform = [](InputState state) {
        state.element |= color(Color::YellowLight);
        if (state.is_placeholder)
            state.element |= dim;
        if (state.focused || state.hovered)
            state.element |= bgcolor(Color::GrayDark);
        return state.element;
    };
    auto input = Input(value, placeholder, option);
    return CatchEvent(input, [onCommit](Event e) {
        if (e == Event::Return) {
            onCommit();
            return true;
        }
        return false;
    });
}

inline std::vector<BoardMenuActionSlot> boardMenuActionSlots(size_t liveBoardCount) {
    std::vector<BoardMenuActionSlot> slots{BoardMenuActionSlot::ConnectToggle};
    if (liveBoardCount > 1)
        slots.push_back(BoardMenuActionSlot::Remove);
    return slots;
}

// Builds one board's full dashboard: connection modal, SysConfig popup,
// menu bar, tab bar/content (Monitor + CH0..CHn), status bar. Call once per
// board at startup; the board switcher picks which already-built dashboard
// is visible. Everything here reads/writes only `board`'s own fields (or
// `busWorker`'s shared queue for this board's bus) — never another board's
// state, so N of these coexisting is safe.
inline Component makeBoardDashboard(BoardSession& board, BusWorker& busWorker,
                                    ScreenInteractive& screen, std::atomic<bool>& running,
                                    int timeoutMs, std::function<void()> openSetup,
                                    std::function<void()> requestRemove,
                                    Component /*globalQuit*/, Component /*globalSetup*/, Component /*globalGroup*/,
                                    Component /*globalPreferences*/,
                                    std::function<size_t()> liveBoardCount,
                                    GetGroupMembership getGroupMembership = {},
                                    SaveGroupAlias saveGroupAlias = {},
                                    JumpToGroup jumpToGroup = {},
                                    SaveBoardName saveBoardName = {}) {
    // ---- Connection inputs (live in the connection modal) ----
    auto baudInp  = Input(&board.baudVal,  "baud");
    auto slaveInp = Input(&board.slaveVal, "id");

    // Port list & selection
    auto portList = std::make_shared<std::vector<std::string>>();
    auto portIdx = std::make_shared<int>(-1);

    auto doScanPorts = [&board, portList, portIdx, &screen] {
        *portList = PsbSerialBus::scanPorts();
        *portIdx = selectedPortIndex(*portList, board.portVal);
        board.portVal = *portIdx >= 0 ? (*portList)[*portIdx] : std::string{};
        screen.PostEvent(Event::Custom);
    };

    auto portDropdown = Dropdown(portList.get(), portIdx.get());
    auto visiblePortDropdown = Maybe(portDropdown, [portList] { return !portList->empty(); });
    auto bScan = Button("Rescan", [doScanPorts] { doScanPorts(); });

    auto doConnect = [&board, &busWorker, &screen, &running, timeoutMs] {
        // board.connected must guard here, not just at each call site: the
        // toggle button below only ever reaches doConnect() while neither
        // is true (it calls doDisconnect() instead when connected), but
        // Connect All (main.cpp) calls board.connect() unconditionally on
        // every board. Without this, re-invoking doConnect() on an already-
        // connected board spawns a second thread that calls
        // client->verifyProtocol() concurrently with the bus worker's own
        // in-flight polling of the same ModbusClientPort — a real data race
        // that crashed the app (segfault in ModbusObject::objectName()),
        // not a harmless redundant no-op.
        if (board.portVal.empty() || board.connecting || board.connected) return;
        board.abortConnect = false;
        board.connecting = true;
        board.connectStart = std::chrono::steady_clock::now();
        uint64_t connectAction = board.messages.beginAction("board", "Connecting to " + board.portVal + "...");
        { std::lock_guard<std::mutex> lk(board.statusMutex); board.statusMsg.clear(); }
        screen.PostEvent(Event::Custom);
        // Enqueued on this bus's own worker queue rather than run on a
        // separate detached thread — PsbSerialBus's own contract is that
        // exactly one thread drives a given bus at a time (see its doc
        // comment), and this bus's worker thread is that one thread,
        // already polling every *other* connected board sharing it. A
        // detached thread calling rebind()/connect()/verifyProtocol()
        // directly raced that polling (and any sibling board's own
        // concurrent connect attempt) on the same non-thread-safe
        // ModbusClientPort — confirmed live via a captured backtrace
        // (segfault in ModbusObject::objectName(), reached through this
        // same verifyProtocol() call) after disconnecting and immediately
        // reconnecting one board while its sibling stayed connected and
        // polling. Enqueuing here — instead of the previous detached
        // thread plus a *second*, separately-queued full-scan item —
        // naturally serializes the whole sequence (connect I/O, then
        // scan) on the one thread already responsible for this bus, no
        // second queue hop needed.
        { std::lock_guard<std::mutex> lk(busWorker.workMutex);
          busWorker.workQueue.push([&board, &busWorker, &screen, &running, timeoutMs, connectAction] {
              int baud = 115200, slave = 1;
              try { baud  = std::stoi(board.baudVal);  } catch (...) {}
              try { slave = std::stoi(board.slaveVal); } catch (...) {}
              // rebind() first so a corrected slave ID takes effect even if
              // the bus itself is already open (a sibling board on this bus
              // connected first).
              board.client->rebind(slave);
              bool ok = board.bus->isConnected() || board.bus->connect(board.portVal, baud, timeoutMs);
              if (ok) ok = board.client->verifyProtocol();
              if (board.abortConnect) ok = false;
              if (!running) { board.connecting = false; return; }
              // A board only counts as connected once it has discovered all
              // its channels, not merely once the protocol handshake
              // passes — otherwise every UI surface reading board.connected
              // (status dot, sidebar indicator, toggle label) would show
              // "connected" while still mid-scan. board.connected is set
              // exactly once, below, from this fuller ok.
              if (ok) {
                  doFullScan(*board.client, board.abortConnect, board.data, screen, running, &board.dataMutex);
                  {
                      std::lock_guard<std::mutex> lk(board.dataMutex);
                      ok = board.data.allChannelsLoaded() && !board.abortConnect;
                      board.pendingChannelCount.store(board.data.numChannels(), std::memory_order_release);
                  }
                  board.pendingSync.store(true, std::memory_order_release);
              }
              board.connected = ok;
              board.data.valid = board.connected.load();
              auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - board.connectStart).count();
              if (board.abortConnect) {
                  board.messages.publish(connectAction, psb::MessageSeverity::Warning,
                                         "board", "Connection aborted");
              } else if (ok) {
                  board.messages.clearStatus(connectAction, "board");
              } else {
                  auto e = board.client->lastError();
                  board.messages.publish(connectAction, psb::MessageSeverity::Error,
                                         "board", "Error: " + (e.empty() ? "connection failed" : e)
                                                  + " (after " + std::to_string(static_cast<int>(elapsed / 1000.0)) + "s)");
              }
              { std::lock_guard<std::mutex> lk(board.statusMutex); board.statusMsg.clear(); }
              board.connecting = false;
              screen.PostEvent(Event::Custom);
          }); }
        busWorker.workCv.notify_one();
    };

    auto doDisconnect = [&board, &busWorker, &screen] {
        board.abortConnect = true;
        // While connecting, the detached thread in doConnect owns the port
        // right now (calling client->rebind()/verifyProtocol() outside the
        // bus worker's queue — see doConnect's own comment). Enqueuing an
        // active disconnect here would run client->disconnect() on the
        // worker thread concurrently with that in-flight call on the same
        // non-thread-safe ModbusClientPort — the same crash class
        // doConnect's board.connected guard fixes for Connect All, but
        // symmetric on Disconnect All. Just flag the abort and let the
        // connect thread unwind itself and post its own refresh, matching
        // the toggle button's own "Abort" behavior below.
        if (board.connecting.load()) return;
        board.connected = false; board.data.valid = false;
        // Enqueue disconnect on this board's bus worker to serialise with
        // in-flight Modbus I/O — avoids use-after-free on the bus's port.
        // Only disconnects the bus if no *other* board on it is still
        // connected — a shared bus stays open for sibling boards.
        { std::lock_guard<std::mutex> lk(busWorker.workMutex);
          busWorker.workQueue.push([&board, &busWorker] {
              board.client->disconnect();
              bool anyOtherConnected = false;
              for (BoardSession* b : busWorker.boards)
                  if (b != &board && b->connected.load()) { anyOtherConnected = true; break; }
              if (!anyOtherConnected) busWorker.bus->disconnect();
          }); }
        busWorker.workCv.notify_one();
        board.tabTitles = {"Monitor"}; board.activeTab = std::min(board.activeTab, 0);
        publishBoardStatus(board, psb::MessageSeverity::Info, "Disconnected");
        screen.PostEvent(Event::Custom);
    };

    // Exposes the same connect/disconnect logic the toggle button below
    // uses, for main.cpp's Connect All/Disconnect All to call directly —
    // see BoardSession::connect/disconnect's own comment.
    board.connect = doConnect;
    board.disconnect = doDisconnect;
    // ---- Connect/Disconnect/Abort toggle button ----
    ButtonOption connBtnOpt{};
    connBtnOpt.transform = [&board](const EntryState& es) -> Element {
        std::string lbl = board.connected.load() ? "Disconnect"
                        : board.connecting.load()  ? "Abort"
                        : "Connect";
        auto e = text("[ " + lbl + " ]");
        if (es.focused) e = e | inverted;
        return e;
    };
    auto bConnToggle = Button("", [&board, &screen, doConnect, doDisconnect, doScanPorts] {
        if (board.connected.load())     doDisconnect();
        else if (board.connecting.load()) board.abortConnect = true;
        else {
            doScanPorts();
            board.showConnModal = true;
            screen.PostEvent(Event::Custom);
        }
    }, connBtnOpt);

    // ---- Connection modal ----
    auto bConnInModal = ActionButton("Connect", [&board, doConnect] {
        if (!board.portVal.empty() && !board.connecting) { doConnect(); board.showConnModal = false; }
    });
    auto bCancelConn = ActionButton("Cancel", [&board, &screen] {
        board.showConnModal = false; screen.PostEvent(Event::Custom);
    });
    auto connModalForm   = Container::Vertical({visiblePortDropdown, bScan, baudInp, slaveInp, bConnInModal, bCancelConn});
    auto connModalPopup  = Renderer(connModalForm, [&board, portList, portIdx, visiblePortDropdown, bScan, baudInp, slaveInp, bConnInModal, bCancelConn] {
        if (*portIdx >= 0 && *portIdx < static_cast<int>(portList->size()))
            board.portVal = (*portList)[*portIdx];
        Element portChoice = portList->empty()
            ? text("(no ports found)") | dim | flex
            : visiblePortDropdown->Render() | flex;
        return vbox({
            text(" Connection Settings — " + board.nickname + " ") | bold | center,
            separator(),
            hbox({ text("Port  : "), portChoice, text(" "), bScan->Render() }),
            hbox({ text("Baud  : "), baudInp->Render()  | size(WIDTH, EQUAL, 8)  }),
            hbox({ text("Slave : "), slaveInp->Render() | size(WIDTH, EQUAL, 5)  }),
            separator(),
            hbox({ bConnInModal->Render(), text("  "), bCancelConn->Render() }) | center,
        }) | border | size(WIDTH, EQUAL, 42);
    });

    // Always available (not gated on connection state) — the exact case
    // this exists for is a stale board that can never connect, which
    // otherwise has no way to leave the topology short of a restart. No
    // confirmation prompt, matching Remove Bus/Remove Board in the wizard
    // (Global Constraints) — reversible via Add.
    auto bRemove = ActionButton("Remove", [requestRemove] { requestRemove(); });
    auto boardName = std::make_shared<std::string>(board.nickname);
    auto boardNameInp = BoardMenuNicknameInput(boardName.get(), "nickname",
                                               [&board, boardName, saveBoardName, &screen] {
                                                   if (!saveBoardName) return;
                                                   std::string previous = board.nickname;
                                                   std::string err = saveBoardName(previous, *boardName);
                                                   if (!err.empty())
                                                       *boardName = previous;
                                                   publishBoardStatus(board,
                                                                      err.empty() ? psb::MessageSeverity::Success
                                                                                  : psb::MessageSeverity::Error,
                                                                      boardNameSaveStatus(err));
                                                   screen.PostEvent(Event::Custom);
                                               });
    auto boardNameBox = Renderer(boardNameInp, [boardName, boardNameInp] {
        return hbox({
                   filler(),
                   boardNameInp->Render() | notflex,
                   filler(),
               }) | size(WIDTH, EQUAL, boardMenuNicknameInputWidth(*boardName));
    });

    // ---- SysConfig popup ----
    auto bSysCfg = ActionButton("Setting", [&board, &screen] {
        if (!board.showSysCfg) {
            std::lock_guard<std::mutex> lk(board.dataMutex);
            if (board.data.valid) syncDataToInputs(board.data, board.inputs);
        }
        board.showSysCfg = !board.showSysCfg; screen.PostEvent(Event::Custom);
    });

    // Working mode is edited only in the Setting dialog. The board menu bar
    // deliberately does not duplicate this control.
    auto scOpMode  = InlineCycler(kOpModes, &board.inputs.opModeIdx, [&board] {
        postWrite(*board.appState, board.inputs, "OpMode",
            [&board] { return board.client->writeOperatingMode(static_cast<OpMode>(board.inputs.opModeIdx)); },
            [&board] {
                const auto cfg = board.client->readSystemConfig();
                std::lock_guard<std::mutex> lk(board.dataMutex);
                board.data.sysCfg = cfg;
            });
    }, /*autoCommit=*/true);
    auto scStartup = InlineCycler(kStartPol, &board.inputs.startupIdx, [&board] {
        postWrite(*board.appState, board.inputs, "StartupPol",
            [&board] { return board.client->writeStartupChannelPolicy((uint16_t)board.inputs.startupIdx); },
            [&board] {
                const auto cfg = board.client->readSystemConfig();
                std::lock_guard<std::mutex> lk(board.dataMutex);
                board.data.sysCfg = cfg;
            });
    });
    auto scSlave = Input(&board.inputs.slaveAddr, "1-247");
    auto scBaud = InlineCycler(kBaudNames, &board.inputs.baudIdx, [] {});

    auto scSaveModbus = ActionButton("Save Modbus", [&board, &busWorker, &screen] {
        uint16_t slaveAddress = 0;
        if (!parseModbusSlaveAddress(board.inputs.slaveAddr, slaveAddress)) {
            publishBoardStatus(board, psb::MessageSeverity::Error, "Error: slave address must be 1-247");
            screen.PostEvent(Event::Custom);
            return;
        }
        if (board.inputs.baudIdx < 0 || board.inputs.baudIdx >= static_cast<int>(kBaudNames.size())) {
            publishBoardStatus(board, psb::MessageSeverity::Error, "Error: invalid baud rate");
            screen.PostEvent(Event::Custom);
            return;
        }

        const std::string stagedSlave = board.inputs.slaveAddr;
        const int stagedBaud = board.inputs.baudIdx;
        const SystemConfig current = board.data.sysCfg;
        uint64_t modbusAction = board.messages.beginAction("board", "Writing Modbus config...");
        { std::lock_guard<std::mutex> lk(board.statusMutex); board.statusMsg.clear(); }
        screen.PostEvent(Event::Custom);

        std::function<void()> item = [&board, &screen, stagedSlave, stagedBaud, current, modbusAction] {
            auto result = saveModbusSettings(
                stagedSlave, stagedBaud, current,
                [&board](uint16_t value) { return board.client->writeSlaveAddress(value); },
                [&board](uint16_t value) { return board.client->writeBaudRateCode(value); });

            if (result == ModbusSettingsSaveResult::Success) {
                const auto cfg = board.client->readSystemConfig();
                {
                    std::lock_guard<std::mutex> lk(board.dataMutex);
                    board.data.sysCfg = cfg;
                }
                board.pendingSync.store(true, std::memory_order_release);
            }
            std::string resultMessage = modbusSettingsStatusMessage(result, board.client->lastError());
            board.messages.publish(modbusAction,
                                   result == ModbusSettingsSaveResult::Success
                                       ? psb::MessageSeverity::Success
                                       : psb::MessageSeverity::Error,
                                   "board", resultMessage);
            { std::lock_guard<std::mutex> lk(board.statusMutex); board.statusMsg.clear(); }
            screen.PostEvent(Event::Custom);
        };

        { std::lock_guard<std::mutex> lk(busWorker.workMutex); busWorker.workQueue.push(std::move(item)); }
        busWorker.workCv.notify_one();
    });

    auto scExtPoll = Input(&board.inputs.extEnvPoll, "0-3600");
    auto scApplyExtPoll = ActionButton("Apply", [&board, &screen] {
        uint16_t sec = 0;
        if (!parseExtEnvPollInterval(board.inputs.extEnvPoll, sec)) {
            publishBoardStatus(board, psb::MessageSeverity::Error,
                               "Error: ext env poll interval must be 0-3600 s");
            screen.PostEvent(Event::Custom);
            return;
        }
        postWrite(*board.appState, board.inputs, "ExtEnvPoll",
            [&board, sec] { return board.client->setExtEnvPollInterval(sec); },
            [&board] {
                const auto si = board.client->readSystemInfo();
                std::lock_guard<std::mutex> lk(board.dataMutex);
                board.data.sysInfo = si;
            });
    });

    auto saveSystemConfig = [&board] {
        postWrite(*board.appState, board.inputs, "Save",
            [&board] { return board.client->sendParamAction(-1, ParamAction::Save); },
            [&board] { board.data.sysCfg = board.client->readSystemConfig(); });
    };
    auto scSave    = Button("Save", saveSystemConfig);
    auto scLoad    = Button("Load",    [&board] { postWrite(*board.appState, board.inputs, "Load",
        [&board] { return board.client->sendParamAction(-1, ParamAction::Load);         }, [&board] { board.data.sysCfg = board.client->readSystemConfig(); }); });
    auto scFactory = Button("Factory", [&board] { postWrite(*board.appState, board.inputs, "Factory",
        [&board] { return board.client->sendParamAction(-1, ParamAction::FactoryReset); }, [&board] { board.data.sysCfg = board.client->readSystemConfig(); }); });
    // SoftwareReset: send reset and mark disconnected — device will reboot.
    auto scReset   = Button("Reset",   [&board] {
        postWrite(*board.appState, board.inputs, "SysReset",
            [&board] { return board.client->sendParamAction(-1, ParamAction::SoftwareReset); },
            [&board] { board.connected = false; board.data.valid = false; board.client->disconnect(); });
        board.showSysCfg = false;
    });
    auto scClose   = Button("Close",   [&board, &screen] { board.showSysCfg = false; screen.PostEvent(Event::Custom); });

    auto sysCfgForm = Container::Vertical({
        scOpMode, scStartup, scSave, scLoad, scFactory,
        scExtPoll, scApplyExtPoll,
        scSlave, scBaud, scSaveModbus,
        scReset, scClose,
    });
    auto sysCfgPopup = Renderer(sysCfgForm, [&board, scOpMode, scStartup, scSave, scLoad, scFactory, scExtPoll, scApplyExtPoll, scSlave, scBaud, scSaveModbus, scReset, scClose] {
        const bool hasExtEnv = board.data.valid && board.data.sysInfo.hasExtEnvSensor();
        Elements extPollRows;
        if (hasExtEnv) {
            extPollRows.push_back(separator());
            extPollRows.push_back(text(" External BME280 (live) ") | bold | center);
            extPollRows.push_back(hbox({ text("Poll Interval s: "),
                                         scExtPoll->Render() | size(WIDTH, EQUAL, 6),
                                         text(" "), scApplyExtPoll->Render() }));
        }
        return vbox({
            text(" System Config — " + board.nickname + " ") | bold | center, separator(),
            hbox({ text("Working Mode  : "), scOpMode->Render()  }),
            hbox({ text("Startup Policy: "), scStartup->Render() }),
            separator(),
            hbox({ scSave->Render(), text("  "), scLoad->Render(), text("  "), scFactory->Render() }) | center,
            vbox(std::move(extPollRows)),
            separator(),
            text(" Modbus (next boot) ") | bold | center,
            hbox({ text("Slave Address : "), scSlave->Render() | size(WIDTH, EQUAL, 8) }),
            hbox({ text("Baud Rate     : "), scBaud->Render() }),
            scSaveModbus->Render() | center,
            separator(),
            scReset->Render() | center,
            separator(),
            scClose->Render() | center,
        }) | border | size(WIDTH, EQUAL, 48);
    });

    auto menuBar = Container::Horizontal({boardNameBox, bConnToggle, bRemove});

    // ---- Tab bar ----
    MenuOption tabOpt = MenuOption::Horizontal();
    tabOpt.entries_option.transform = [](const EntryState& e) -> Element {
        auto t = text("  " + e.label + "  ");
        if (e.active)                t = t | bold | color(Color::Cyan);
        if (e.focused && !e.active)  t = t | inverted;
        if (!e.active && !e.focused) t = t | dim;
        return t;
    };
    auto tabBar = Menu(&board.tabTitles, &board.activeTab, tabOpt);

    // ---- Tab content: Monitor + CH0..CH15 ----
    Components tabComponents = { makeMonitorTab(*board.appState, board.inputs) };
    for (int ch = 0; ch < MAX_CHANNELS; ++ch)
        tabComponents.push_back(makeChannelTab(*board.appState, board.inputs,
                                               [&board] { return board.nickname; }, ch,
                                               getGroupMembership, saveGroupAlias, jumpToGroup));
    auto tabContent = Container::Tab(tabComponents, &board.activeTab);

    // ---- Status bar (connection details + SysConfig; Connect lives in the menu) ----
    auto statusBar    = Container::Horizontal({bSysCfg});
    auto mainContainer = Container::Vertical({menuBar, tabBar, tabContent, statusBar});

    auto root = Renderer(mainContainer, [&board, &screen, boardName, boardNameInp, boardNameBox, bConnToggle, bRemove,
                                         tabBar, tabContent, bSysCfg, liveBoardCount] {
        if (board.pendingSync.exchange(false, std::memory_order_acq_rel)) {
            std::lock_guard<std::mutex> lk(board.dataMutex);
            if (board.connected.load() && board.data.valid) {
                int nc = board.pendingChannelCount.exchange(-1, std::memory_order_acq_rel);
                if (nc >= 0) {
                    rebuildChannelTitles(board.tabTitles, nc);
                    int maxTab = static_cast<int>(board.tabTitles.size()) - 1;
                    if (board.activeTab > maxTab) board.activeTab = maxTab;
                }
                syncDataToInputs(board.data, board.inputs);
            }
        }
        reconcileDisconnectedTabs(
            board.connected.load() && board.data.valid, board.tabTitles, board.activeTab);

        std::string msg;
        bool isErr = false;
        if (auto current = board.messages.currentStatus(); current.has_value()) {
            auto line = boardStatusLine(*current);
            msg = std::move(line.text);
            isErr = line.isError;
        } else {
            { std::lock_guard<std::mutex> lk(board.statusMutex); msg = board.statusMsg; }
            isErr = msg.find("Error") != std::string::npos;
        }

        std::string fwTxt = "--", protoTxt = "--";
        std::string uptimeTxt = "--s";
        bool hasEnvSensor = false;
        std::string extEnvTxt;
        uint16_t extEnvStatus = 0;
        char tmpS[16], humS[16];
        tmpS[0] = humS[0] = 0;
        if (board.data.valid) {
            const auto& si = board.data.sysInfo;
            fwTxt    = reg::formatFwVersion(si.fwVersion);
            protoTxt = std::to_string(si.protoMajor) + "." + std::to_string(si.protoMinor);
            uptimeTxt = fmtUptime(si.uptimeSec);
            hasEnvSensor = (si.sysCapFlags & SysCap::ENV_SENSOR) != 0;
            if (hasEnvSensor) {
                snprintf(tmpS, sizeof(tmpS), "%.1fC",  si.boardTempRaw    * 0.1);
                snprintf(humS, sizeof(humS), "%.1f%%", si.boardHumidityRaw * 0.1);
            }
            if (si.hasExtEnvSensor()) {
                extEnvTxt = fmtExtEnvTelemetry(si);
                extEnvStatus = si.extEnvStatus;
            }
        }

        // --- Breathing green: cosine wave 0→1→0 over 2 s ----
        auto breathColor = []() -> Color {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count() % 2000;
            double b = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(ms) / 2000.0);
            return Color::RGB(0, 50 + static_cast<int>(b * 200), 0);
        };

        bool sysStale = board.connected.load() && board.data.sysStale(kSysStaleThreshold);
        Element connDotEl;
        if (sysStale) {
            connDotEl = text(" \xe2\x97\x8f ") | color(Color::Red) | bold;
        } else if (board.connected.load()) {
            connDotEl = text(" \xe2\x97\x8f ") | color(breathColor()) | bold;
        } else if (board.connecting.load()) {
            connDotEl = text(" \xe2\x8f\xb3 ") | color(Color::Yellow) | bold;
        } else {
            connDotEl = text(" \xe2\x97\x8b ") | color(Color::GrayDark);
        }

        // --- Menu bar ---
        bool isOnline = board.connected.load();
        Element centerGroup;
        if (isOnline) {
            std::string telemetry = " " + uptimeTxt;
            if (hasEnvSensor)
                telemetry += "  |  T: " + std::string(tmpS) + "  H: " + std::string(humS);
            Elements centerParts = { connDotEl, text(telemetry) };
            if (!extEnvTxt.empty()) {
                auto extEl = text("  |  " + extEnvTxt);
                if ((extEnvStatus & ExtEnvStatus::FAULT) || !(extEnvStatus & ExtEnvStatus::PRESENT)) {
                    extEl = extEl | color(Color::Red);
                } else if (extEnvStatus & (ExtEnvStatus::STALE | ExtEnvStatus::PAUSED)) {
                    extEl = extEl | color(Color::Yellow);
                }
                centerParts.push_back(std::move(extEl));
            }
            centerParts.push_back(text(" "));
            centerGroup = hbox(std::move(centerParts));
        } else {
            centerGroup = text("");
        }
        // Remove only makes sense with a sibling to remove down to — see
        // Global Constraints. App-level actions are intentionally rendered
        // only by board_switcher.h's dedicated top-level menu bar; this row
        // contains board-level controls only.
        size_t boardCount = liveBoardCount();
        auto actionSlots = boardMenuActionSlots(boardCount);
        Elements actionElements;
        for (auto slot : actionSlots) {
            if (!actionElements.empty()) actionElements.push_back(text(" "));
            if (slot == BoardMenuActionSlot::ConnectToggle)
                actionElements.push_back(bConnToggle->Render());
            else if (slot == BoardMenuActionSlot::Remove)
                actionElements.push_back(bRemove->Render());
        }
        auto identity = boardMenuIdentityLabels(board);
        if (!boardNameInp->Focused())
            *boardName = identity.boardName;
        Elements menuBarParts = {
            boardNameBox->Render() | bold | color(Color::YellowLight),
            separator(),
            text(" " + identity.channelVariant + " "),
            filler(),
            centerGroup,
            filler(),
        };
        for (auto& action : actionElements)
            menuBarParts.push_back(std::move(action));
        auto menuBarEl = boardMenuChrome(hbox(std::move(menuBarParts)));

        // --- Status bar (static colour — no breathing) ---
        auto connColor = board.connected.load() ? Color::Green
                       : board.connecting.load()  ? Color::Yellow
                       : Color::GrayDark;
        Element connTextEl;
        if (board.connected.load()) {
            connTextEl = text(" " + board.portVal + " @" + board.baudVal + " #" + board.slaveVal + " ") | color(connColor);
        } else if (board.connecting.load()) {
            connTextEl = text(" Connecting... ") | color(Color::Yellow);
        } else {
            connTextEl = text(" offline ") | color(Color::GrayDark);
        }

        auto statusBarEl = hbox({
            text(" " + msg + " ") | (isErr ? color(Color::Red) : color(Color::Green))
                                  | size(WIDTH, GREATER_THAN, 30),
            filler(),
            text(isOnline ? " FW:" + fwTxt + "  Proto:" + protoTxt + "  " : " "),
            filler(),
            connTextEl,
            text(" "),
            bSysCfg->Render(),
        });

        return vbox({
            menuBarEl,
            separator(),
            hbox({ tabBar->Render() | flex }),
            separator(),
            tabContent->Render() | flex,
            separator(),
            statusBarEl,
        });
    }) | Modal(sysCfgPopup,  &board.showSysCfg)
       | Modal(connModalPopup, &board.showConnModal)
       | CatchEvent([&board, &screen](Event e) {
           if (board.showSysCfg    && e == Event::Escape) { board.showSysCfg    = false; screen.PostEvent(Event::Custom); return true; }
           if (board.showConnModal && e == Event::Escape) { board.showConnModal  = false; screen.PostEvent(Event::Custom); return true; }
           return false;
       });

    return root;
}

} // namespace psb::tui
