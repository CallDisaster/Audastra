#include "MapTestCommand.h"
#include "War3MapCore/ApplicationPaths.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Match/MatchPlan.h"
#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/Services/LuaTestMailboxSession.h"
#include "War3MapCore/Services/MapTestWorkspace.h"
#include "War3MapCore/Services/LuaFolderSave.h"
#include "War3MapCore/Services/LuaObjectSnapshot.h"
#include "War3MapCore/Runtime/LuaModuleNames.h"
#include "War3MapCore/Resources/ImportTable.h"
#include <cwctype>

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <algorithm>
#include <cmath>
#include <stdexcept>

// 命令行地图测试：与编辑器 F9 同一准备、预检、启动与 Lua 邮箱链路，便于脚本与 Agent 验证。
// 只写入本次新建的独占目录和游戏 Maps/Audastra 短路径副本；游戏退出后按租约清理。
namespace {
namespace Services = War3Map::Services;
namespace Script = War3Map::Script;

struct Reload { double after = 0; std::string module; std::filesystem::path file; bool sent = false; std::uint32_t sequence = 0; };
struct Event { double after = 0; Script::MapTestInput input; std::filesystem::path screenshot; bool done = false; };

double Number(const wchar_t* text) {
    std::size_t used = 0; const std::wstring value(text); const double result = std::stod(value, &used);
    if (used != value.size() || !std::isfinite(result) || result < 0 || result > 86400) throw std::invalid_argument("invalid time/coordinate");
    return result;
}

std::string Utf8(std::wstring_view value) {
    const auto text = std::filesystem::path(value).u8string();
    return std::string(text.begin(), text.end());
}
void Print(const std::vector<War3Map::Diagnostic>& diagnostics) {
    for (const auto& d : diagnostics) std::cerr << d.subsystem << '\t' << d.code << '\t' << d.message << '\n';
}

struct Source { // 拿哪张图、用哪个游戏来测
    std::filesystem::path map, game, helpers, ydwe, dependencies, luaFolder;
    std::string luaDeletionApproval;
    Services::MapTestLuaEngine engine = Services::MapTestLuaEngine::Owned;
    bool hotReload = true, slk = false;
    // 认得这个选项时读进来（index 跟着往后走）；写得不对时抛出异常。
    bool Read(const std::wstring& option, int argc, wchar_t** argv, int& index) {
        if (option == L"--no-hot-reload") { hotReload = false; return true; }
        if (option == L"--slk") { slk = true; return true; }
        if (index + 1 >= argc) return false;
        const std::wstring value = argv[index + 1];
        if (option == L"--ydwe") ydwe = value;
        else if (option == L"--external-dependencies" && dependencies.empty() && !value.empty()) dependencies = value;
        else if (option == L"--lua-folder" && luaFolder.empty()) luaFolder = value;
        else if (option == L"--confirm-lua-deletions" && luaDeletionApproval.empty()) luaDeletionApproval = Utf8(value);
        else if (option == L"--lua-engine" && (value == L"owned" || value == L"ydwe"))
            engine = value == L"ydwe" ? Services::MapTestLuaEngine::Ydwe : Services::MapTestLuaEngine::Owned;
        else return false;
        ++index;
        return true;
    }
};
struct Prepared { // 本次运行的独占目录和里面冻结好的副本
    std::filesystem::path run;
    std::string sourceSha256;
    std::shared_ptr<Services::MapTestWorkspaceLease> files, input;
    Services::MapTestArtifact artifact;
    War3Map::Status Cleanup() const {
        auto status = files->Cleanup(true);
        if (input) {
            auto more = input->Cleanup(true);
            status.diagnostics.insert(status.diagnostics.end(), more.diagnostics.begin(), more.diagnostics.end());
        }
        return status;
    }
};
// 原因已经打印过时返回空。
std::optional<Prepared> Prepare(const Source& source, const Services::MapTestProgress& progress) {
    const auto sha = War3Map::Sha256File(source.map);
    if (!sha.Succeeded()) { Print(sha.diagnostics); return std::nullopt; }
    wchar_t temp[MAX_PATH + 1]{};
    if (!GetTempPathW(MAX_PATH, temp)) return std::nullopt;
    Prepared prepared;
    prepared.sourceSha256 = *sha.value;
    prepared.run = std::filesystem::path(temp) / (L"audastra-cli-test-" + std::to_wstring(GetCurrentProcessId())
        + L"-" + std::to_wstring(GetTickCount64()));
    const auto& run = prepared.run;
    std::error_code error;
    if (!std::filesystem::create_directory(run, error) || error) { std::cerr << "cannot create test directory\n"; return std::nullopt; }
    auto workspace = Services::FreezeMapTestWorkspace(run);
    if (!workspace.Succeeded() || !workspace.value) { Print(workspace.diagnostics); return std::nullopt; }
    prepared.files = std::move(*workspace.value);

    Services::MapTestRequest request;
    request.inputMap = std::filesystem::absolute(source.map); request.sourceMap = request.inputMap;
    request.expectedInputSha256 = *sha.value;
    request.gameRoot = std::filesystem::absolute(source.game); request.workspace = run / "prepared";
    request.runtimeYdweRoot = source.ydwe;
    request.externalDependenciesDirectory = Services::ResolveCliExternalDependenciesDirectory(source.dependencies);
    request.runtimeBridge = std::filesystem::absolute(source.helpers) / "audastra-warcraft-launcher.exe";
    request.runtimeBootstrap = std::filesystem::absolute(source.helpers) / "audastra-warcraft-bootstrap.dll";
    request.handwrittenLuaEngine = source.engine; request.handwrittenLuaHotReload = source.hotReload;
    request.optimizeSlk = source.slk; // 与编辑器设置里的“SLK 优化”相同
    // Lua 文件夹输入与界面一样写进独立的输入目录再冻结：本次运行目录须在初次冻结时为空，
    // 冻结后的目录句柄也不允许候选保存再锁父目录。
    {
        const auto inputRun = std::filesystem::path(run.native() + L".input");
        if (!std::filesystem::create_directory(inputRun, error) || error) { std::cerr << "cannot create test input directory\n"; return std::nullopt; }
        auto staged = request;
        staged.workspace = inputRun / "prepared";
        const auto luaInput = Services::PrepareLuaFolderTestInput(staged, source.luaFolder, source.luaDeletionApproval);
        if (!luaInput.Succeeded()) { Print(luaInput.diagnostics); return std::nullopt; }
        if (staged.inputMap == request.inputMap) std::filesystem::remove(inputRun, error);
        else {
            auto frozen = Services::FreezeMapTestWorkspace(inputRun);
            if (!frozen.Succeeded() || !frozen.value) { Print(frozen.diagnostics); return std::nullopt; }
            prepared.input = std::move(*frozen.value);
            request.inputMap = staged.inputMap;
            request.expectedInputSha256 = staged.expectedInputSha256;
        }
    }
    auto artifact = Services::PrepareLuaAwareMapTest(request, Script::OptimizeMapTestSlk, progress);
    Print(artifact.diagnostics);
    if (!artifact.Succeeded() || !artifact.value) return std::nullopt;
    const auto refreshed = prepared.files->Refresh();
    if (!refreshed.Succeeded()) { Print(refreshed.diagnostics); return std::nullopt; }
    prepared.artifact = std::move(*artifact.value);
    return prepared;
}
void PrintProcessExits(const Script::MapTestLaunchLease& lease) {
    for (const auto& process : lease.ProcessExits())
        std::cout << "process_exit=" << nlohmann::json{{"pid",process.processId},{"launcher",process.launcher},{"game",process.game},
            {"known",process.known},{"exit_code",process.exitCode},{"program",process.program}}.dump() << std::endl;
}
}

int RunMapTest(int argc, wchar_t** argv) {
    if (argc < 5) return 2;
    Source source{argv[2], argv[3], argv[4]};
    double seconds = 60;
    double exitTimeout = 120;
    bool stopAfter = false, hidden = false, backgroundPlay = false, pressSpace = false, cloaked = false;
    std::vector<Reload> reloads;
    std::vector<Event> events;
    bool closeRequested = false;
    Services::MapTestDisplay display;
    bool windowSpecified = false, rendererSpecified = false;
    try {
    for (int index = 5; index < argc; ++index) {
        const std::wstring option = argv[index];
        if (source.Read(option, argc, argv, index)) continue;
        if (option == L"--seconds" && index + 1 < argc) seconds = Number(argv[++index]);
        else if (option == L"--exit-timeout" && index + 1 < argc) exitTimeout = Number(argv[++index]);
        else if (option == L"--stop") stopAfter = true;
        else if (option == L"--hidden") hidden = true;
        else if (option == L"--background-play") backgroundPlay = true;
        // 显示设置（与编辑器设置 → 地图测试相同）；看不见的测试会退回默认。
        else if (option == L"--window-mode" && index + 1 < argc && !windowSpecified) {
            const auto mode = Services::ParseMapTestWindowMode(Utf8(argv[++index]));
            if (!mode) return 2;
            display.windowMode = *mode; windowSpecified = true;
        }
        else if (option == L"--renderer" && index + 1 < argc && !rendererSpecified) {
            const auto renderer = Services::ParseMapTestRenderer(Utf8(argv[++index]));
            if (!renderer) return 2;
            display.renderer = *renderer; rendererSpecified = true;
        }
        else if (option == L"--cursor-lock") display.cursorLock = true;
        // 隐身同时要求已核验的后台能力，不静默改成其他桌面策略。
        else if (option == L"--cloaked") { cloaked = true; hidden = true; }
        // 每 2 秒给游戏发一次空格，越过载入后的“按任意键继续”。
        else if (option == L"--press-space") pressSpace = true;
        // --screenshot-after 秒 输出.tga：让游戏自己截一张图，移到给定路径。
        else if (option == L"--screenshot-after" && index + 2 < argc) {
            if (!*argv[index + 2]) return 2;
            events.push_back({Number(argv[index + 1]), {}, argv[index + 2]}); index += 2;
        }
        else if (option == L"--click-after" && index + 3 < argc) {
            events.push_back({Number(argv[index + 1]), {Script::MapTestInputKind::Click, Number(argv[index + 2]), Number(argv[index + 3]), {}}}); index += 3;
        }
        else if (option == L"--key-after" && index + 2 < argc) {
            const auto parsed = Script::ParseMapTestKeys(Utf8(argv[index + 2]));
            if (!parsed.Succeeded() || !parsed.value) { Print(parsed.diagnostics); return 2; }
            events.push_back({Number(argv[index + 1]), {Script::MapTestInputKind::Key, 0, 0, *parsed.value}}); index += 2;
        }
        else if (option == L"--close-after" && index + 1 < argc) {
            if (closeRequested) return 2; closeRequested = true;
            events.push_back({Number(argv[++index]), {Script::MapTestInputKind::Close}});
        }
        else if (option == L"--reload-module-after" && index + 2 < argc) {
            reloads.push_back({Number(argv[index + 1]), Utf8(argv[index + 2]), {}}); index += 2;
        }
        else if (option == L"--reload-after" && index + 3 < argc) {
            Reload reload;
            reload.after = Number(argv[index + 1]); reload.module = Utf8(argv[index + 2]); reload.file = argv[index + 3];
            reloads.push_back(std::move(reload)); index += 3;
        } else return 2;
    }
    } catch (const std::exception&) { std::cerr << "MAP_TEST_INPUT_ARGUMENT: invalid numeric argument\n"; return 2; }
    if (!seconds || !exitTimeout || exitTimeout > 3600 || events.size() > 128 || (closeRequested && stopAfter)) return 2;
    double firstInput = seconds + 1;
    for (const auto& event : events) {
        if (event.after >= seconds || (!event.screenshot.empty() && event.screenshot.extension() != L".tga")) return 2;
        if (event.screenshot.empty()) {
            if (!cloaked) { std::cerr << "MAP_TEST_INPUT_UNSUPPORTED: scheduled input requires --cloaked\n"; return 2; }
            const auto valid = Script::ValidateMapTestInput(event.input); if (!valid.Succeeded()) { Print(valid.diagnostics); return 2; }
            firstInput = std::min(firstInput, event.after);
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.after < b.after; });
    const auto progress = [](std::string_view stage) { std::cout << "stage=" << stage << '\n'; };
    auto prepared = Prepare(source, progress);
    if (!prepared) return 1;
    auto& artifact = prepared->artifact;
    const auto& run = prepared->run;
    artifact.hiddenDesktop = hidden;
    artifact.backgroundPlay = backgroundPlay;
    artifact.cloakedWindow = cloaked;
    artifact.display = display;
    auto launched = Script::LaunchMapTest(artifact, progress);
    Print(launched.diagnostics);
    if (!launched.Succeeded() || !launched.value) {
        (void)prepared->Cleanup();
        return 1;
    }
    const auto& receipt = *launched.value;
    std::cout << "launched=true\nlauncher_pid=" << receipt.launcherProcessId << "\nlua_entries=" << receipt.luaEntryModules.size()
        << "\nlua_mailbox=" << (receipt.luaMailbox ? "true" : "false") << "\nlua_hot_reload=" << (receipt.luaHotReload ? "true" : "false")
        << std::endl;

    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    std::uint32_t lastDiagnostic = 0;
    std::string lastState;
    std::string lastRuntime;
    double lastSpace = -2;
    bool inputFailed = false, shotFailed = false, stopped = false;
    bool exitStarted = false;
    std::size_t exitStep = 0;
    double exitNextDue = 0;
    std::string exitStage = "not_requested";
    const auto exitPlan = Script::MapTestNormalExit127();
    const auto gameHasExited = [&] {
        bool seen = false;
        for (const auto& process : receipt.lease->ProcessExits()) if (process.game) {
            seen = true; if (!process.known) return false;
        }
        return seen;
    };
    const auto logInput = [&](const Script::MapTestInput& input, double planned, std::string_view origin) {
        const auto result = receipt.lease->SendTestInput(input);
        nlohmann::json line{{"elapsed_seconds", elapsed()}, {"scheduled_seconds", planned}, {"origin", origin},
            {"kind", input.kind == Script::MapTestInputKind::Click ? "click" : input.kind == Script::MapTestInputKind::Key ? "key" : "close"},
            {"ui_x", input.x}, {"ui_y", input.y}, {"keys", input.keys}, {"transport_complete", result.Succeeded()},
            {"pid", nullptr}, {"hwnd", nullptr}, {"method", "none"}};
        if (result.Succeeded() && result.value) {
            const auto& value = *result.value;
            line.update({{"pid", value.processId}, {"hwnd", value.window}, {"sequence", value.sequence}, {"client_width", value.width},
                {"client_height", value.height}, {"pixel_x", value.pixelX}, {"pixel_y", value.pixelY}, {"method", value.method},
                {"virtual_cursor_observed", value.cursorObserved}, {"virtual_key_observed", value.keyObserved}, {"coordinate_space", "target_window_dpi_client"}});
        } else {
            if (origin != "startup_space") Print(result.diagnostics);
            line["error"] = result.diagnostics.empty() ? "MAP_TEST_INPUT_FAILED" : result.diagnostics.front().code;
            line["owned_job_pids"] = receipt.lease->ProcessIds();
            line["diagnostics"] = nlohmann::json::array();
            for (const auto& diagnostic : result.diagnostics)
                line["diagnostics"].push_back({{"code", diagnostic.code}, {"message", diagnostic.message}});
        }
        std::cout << "test_input=" << line.dump() << std::endl;
        return result.Succeeded();
    };
    const auto pollRuntime = [&] {
        if (!receipt.lease) return;
        const auto runtime = receipt.lease->QueryRuntimeEvidence();
        if (runtime.Succeeded() && runtime.value) {
            const auto& v = *runtime.value;
            const auto json = nlohmann::json{{"state", v.state}, {"session_nonce", v.sessionNonce},
                {"map_sha256", v.mapSha256}, {"process_id", v.processId}, {"process_created", v.processCreated},
                {"epoch", v.epoch}, {"module_loaded", v.moduleLoaded}, {"handshake_success", v.handshakeSuccess},
                {"runtime_sha256", v.runtimeSha256}, {"expected_sha256", v.expectedSha256},
                {"phase_started_ms", v.loadedMs}, {"installed_ms", v.installedMs}, {"hello_ms", v.helloMs},
                {"report_ms", v.reportMs}, {"status", v.status}, {"host_deadline", v.hostDeadline}}.dump();
            if (json != lastRuntime) { lastRuntime = json; std::cout << "runtime_evidence=" << json << std::endl; }
        } else if (!runtime.diagnostics.empty()) {
            const auto& diagnostic = runtime.diagnostics.back();
            const auto key = diagnostic.code + diagnostic.message;
            if (key != lastRuntime) { lastRuntime = key; std::cout << "runtime_evidence_error=" << diagnostic.code << std::endl; }
        }
    };
    const auto recordRetained = [&] {
        nlohmann::json state{{"elapsed_seconds",elapsed()},{"normal_exit_started",exitStarted},
            {"exit_stage",exitStage},{"workspace",Utf8(run.wstring())},{"map_sha256",prepared->sourceSha256},
            {"scene","unknown; inspect captured frame"}};
        const auto runtime = receipt.lease->QueryRuntimeEvidence();
        if (runtime.Succeeded() && runtime.value) state["runtime_session"] = {{"nonce",runtime.value->sessionNonce},
            {"process_id",runtime.value->processId},{"process_created",runtime.value->processCreated},
            {"epoch",runtime.value->epoch},{"state",runtime.value->state},{"runtime_sha256",runtime.value->runtimeSha256}};
        const auto snapshot = receipt.lease->InspectRetainedState();
        if (snapshot.Succeeded() && snapshot.value) {
            const auto& value = *snapshot.value;
            state["active_process_ids"] = value.activeProcessIds;
            state["prepared_map"] = Utf8(value.preparedMap.wstring()); state["game_map_copy"] = Utf8(value.gameMapCopy.wstring());
            state["launcher_receipt"] = value.launcherReceipts.empty() ? std::string() : Utf8(value.launcherReceipts.front().wstring());
            state["window_enumeration_complete"] = value.windowEnumerationComplete;
            state["windows"] = nlohmann::json::array();
            for (const auto& window : value.windows) state["windows"].push_back({{"hwnd",window.window},
                {"pid",window.processId},{"thread",window.threadId},{"class",window.className},{"visible",window.visible},
                {"minimized",window.minimized},{"width",window.width},{"height",window.height},
                {"dwm_cloak_known",window.cloakKnown},{"dwm_cloak_flags",window.cloakFlags},{"input_receiver",window.inputReceiver}});
            state["processes"] = nlohmann::json::array();
            for (const auto& process : value.processes) state["processes"].push_back({{"pid",process.processId},
                {"launcher",process.launcher},{"game",process.game},{"exit_known",process.known},{"exit_code",process.exitCode}});
        } else Print(snapshot.diagnostics);
        const auto frame = receipt.lease->RequestGameScreenshot(5000);
        std::error_code copied, ignored; const auto destination = run / "exit-timeout.tga";
        if (frame.Succeeded() && frame.value && std::filesystem::copy_file(*frame.value,destination,std::filesystem::copy_options::none,copied)) {
            std::filesystem::remove(*frame.value,ignored); state["screenshot"] = Utf8(destination.wstring());
        } else { state["screenshot"] = nullptr; Print(frame.diagnostics); }
        std::cout << "retained_test_state=" << state.dump() << std::endl;
    };
    while ((elapsed() < seconds || (exitStarted && exitStep < exitPlan.size())) && receipt.lease && receipt.lease->IsActive()) {
        pollRuntime();
        // 显式菜单输入开始后停止自动空格，避免影响随后菜单/确认框。
        if (!exitStarted && pressSpace && elapsed() < firstInput && elapsed() - lastSpace >= 2) {
            lastSpace = elapsed();
            if (cloaked) (void)logInput({Script::MapTestInputKind::Key, 0, 0, {VK_SPACE}}, lastSpace, "startup_space");
            else (void)receipt.lease->PressSpace();
        }
        for (auto& event : events) {
            if (event.done || elapsed() < event.after) continue;
            event.done = true;
            if (event.screenshot.empty()) {
                if (event.input.kind == Script::MapTestInputKind::Close) {
                    exitStarted = true; exitNextDue = elapsed(); exitStage = "requested";
                    std::size_t cancelled = 0;
                    for (auto& pending : events) if (!pending.done) { pending.done = true; ++cancelled; }
                    std::cout << "normal_exit_started=" << nlohmann::json{{"elapsed_seconds",elapsed()},
                        {"method","owned_native_confirmation_127"},{"cancelled_events",cancelled},
                        {"startup_input_disabled",true}}.dump() << std::endl;
                    break;
                }
                if (!logInput(event.input, event.after, "scheduled")) { inputFailed = true; break; }
                continue;
            }
            const auto taken = receipt.lease->RequestGameScreenshot(5000);
            Print(taken.diagnostics);
            std::error_code copied, ignored;
            // 游戏目录和输出可能不在同一个盘：先复制，复制成功再删游戏写的那张。
            const bool saved = taken.Succeeded() && taken.value
                && std::filesystem::copy_file(*taken.value, event.screenshot, std::filesystem::copy_options::overwrite_existing, copied);
            if (saved) std::filesystem::remove(*taken.value, ignored);
            if (!saved) shotFailed = true;
            std::cout << "[" << elapsed() << "s] screenshot=" << (saved ? "true" : "false") << " output=" << War3Map::IO::PathUtf8(event.screenshot)
                << (copied ? " copy_error=" + copied.message() : std::string{}) << std::endl;
        }
        if (exitStarted && !inputFailed && exitStep < exitPlan.size() && elapsed() >= exitNextDue && receipt.lease->IsActive()) {
            if (gameHasExited()) {
                exitStep = exitPlan.size(); exitStage = "game_exited_waiting_for_job";
            } else {
                const auto& step = exitPlan[exitStep]; exitStage = step.stage;
                std::cout << "normal_exit_stage=" << nlohmann::json{{"stage",exitStage},{"elapsed_seconds",elapsed()}}.dump() << std::endl;
                if (!logInput(step.input, elapsed(), "normal_exit")) {
                    // 原窗口可能先于进程销毁；继续等原进程终态，不能提前丢弃清理租约。
                    std::cout << "normal_exit_transport_unconfirmed=true\n";
                    exitStep = exitPlan.size(); exitStage += "_transport_unconfirmed";
                    continue;
                }
                ++exitStep;
                exitNextDue = elapsed() + (exitStep < exitPlan.size() ? exitPlan[exitStep].delaySeconds : 0);
            }
        }
        if (inputFailed) break;
        if (receipt.luaMailbox && !exitStarted) {
            const auto query = Services::QueryLuaTestReload(*receipt.luaMailbox);
            if (query.Succeeded() && query.value) {
                const auto& snapshot = *query.value;
                if (snapshot.runtimeDiagnosticSequence && snapshot.runtimeDiagnosticSequence != lastDiagnostic) {
                    lastDiagnostic = snapshot.runtimeDiagnosticSequence;
                    std::cout << "[" << elapsed() << "s] lua: " << snapshot.runtimeMessage << std::endl;
                }
                const auto state = std::to_string(static_cast<int>(snapshot.state)) + "/" + std::to_string(snapshot.sequence);
                if (state != lastState) {
                    lastState = state;
                    std::cout << "[" << elapsed() << "s] mailbox_state=" << static_cast<int>(snapshot.state)
                        << " sequence=" << snapshot.sequence << " result=" << static_cast<int>(snapshot.resultCode)
                        << (snapshot.message.empty() ? "" : " message=" + snapshot.message) << std::endl;
                }
                for (auto& reload : reloads) {
                    if (reload.sent || elapsed() < reload.after || snapshot.state == Services::LuaTestReloadState::Starting
                        || snapshot.state == Services::LuaTestReloadState::Queued || snapshot.state == Services::LuaTestReloadState::Running)
                        continue;
                    auto bytes = [&]() -> War3Map::Result<std::vector<std::byte>> {
                        if (!reload.file.empty()) {
                            auto extension = reload.file.extension().wstring();
                              std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
                            if (extension == L".ai") return War3Map::Result<std::vector<std::byte>>::Failure("LuaFolder", "SCRIPT_SOURCE_EXTENSION_DENIED", "引导成员不能作为Lua文本来源。");
                            return War3Map::IO::ReadFileBytes(reload.file, 1024 * 1024);
                        }
                        auto link = Services::ReadLuaFolderLinkFile(source.map);
                        if (!link.Succeeded()) return {std::nullopt, link.diagnostics};
                        const auto folder = source.luaFolder.empty() ? *link.value : std::optional(source.luaFolder);
                          auto files = War3Map::Result<std::vector<Services::LuaFolderFile>>::Success({});
                          bool fromFolder = false;
                        if (folder) {
                            const auto captured = Services::CaptureLuaFolder(*folder, true);
                            if (!captured.Succeeded()) return {std::nullopt, captured.diagnostics};
                              if (!captured.value->missing) { files.value = captured.value->files; fromFolder = true; }
                        }
                          if (!fromFolder) files = Services::CaptureMapLuaFiles(source.map);
                        if (!files.Succeeded()) return {std::nullopt, files.diagnostics};
                        auto wanted = Audastra::Runtime32::LuaModuleMember(reload.module);
                          const auto wantedKey = War3Map::Resources::CanonicalImportPath(wanted);
                          if (!wantedKey.Succeeded()) return {std::nullopt, wantedKey.diagnostics};
                        const auto found = std::find_if(files.value->begin(), files.value->end(), [&](const auto& file) {
                              return War3Map::Resources::CanonicalImportPath(file.path).value == wantedKey.value;
                        });
                        if (found == files.value->end()) return War3Map::Result<std::vector<std::byte>>::Failure("LuaFolder", "LUA_FOLDER_FILE_MISSING", "当前Lua来源没有热重载模块：" + reload.module);
                        return War3Map::Result<std::vector<std::byte>>::Success(*found->bytes);
                    }();
                    if (!bytes.Succeeded()) { Print(bytes.diagnostics); reload.sent = true; continue; }
                    const std::string code(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size());
                    const auto sent = Services::SubmitLuaTestReload(*receipt.luaMailbox,
                        {"module:" + reload.module, code, snapshot.generation});
                    reload.sent = true;
                    if (!sent.Succeeded() || !sent.value) { Print(sent.diagnostics); continue; }
                    reload.sequence = *sent.value;
                    std::cout << "[" << elapsed() << "s] reload_sent module=" << reload.module << " sequence=" << reload.sequence << std::endl;
                    break;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::cout << "observation_done=true\nwaiting_for_game_exit=true" << std::endl;
    // --stop：观察结束后结束本次启动的进程树（与编辑器 map_test_stop 相同）。
    if (stopAfter && receipt.lease && receipt.lease->IsActive()) {
        const auto stopResult = receipt.lease->Stop();
        Print(stopResult.diagnostics);
        std::cout << "stop_requested=" << (stopResult.Succeeded() ? "true" : "false") << std::endl;
    }
    stopped = stopAfter;
    if (inputFailed && !stopAfter) { recordRetained(); std::cout << "test_failed=true\nactive_game_retained=true\n"; return 1; }
    const auto waitStart = std::chrono::steady_clock::now();
    while (receipt.lease && receipt.lease->IsActive()) {
        pollRuntime();
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - waitStart).count() >= exitTimeout) {
            recordRetained();
            std::cerr << "MAP_TEST_EXIT_TIMEOUT: no forced termination; test process and copies retained\n"; return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    pollRuntime();
    bool exitKnown = false, gameExitZero = true;
    if (receipt.lease) {
        PrintProcessExits(*receipt.lease);
        for (const auto& process : receipt.lease->ProcessExits())
            if (process.game) { exitKnown = true; gameExitZero &= process.known && process.exitCode == 0; }
    }
    if (const auto crash = receipt.lease ? receipt.lease->CrashReport() : std::nullopt)
        std::cout << "game_crash=" << nlohmann::json{{"report",War3Map::IO::GenericPathUtf8(crash->file)},{"reasons",crash->reasons},
            {"stack",crash->stack}}.dump() << std::endl;
    const auto cleaned = receipt.lease ? receipt.lease->Cleanup() : War3Map::Status::Ok();
    Print(cleaned.diagnostics);
    const auto files = prepared->Cleanup();
    Print(files.diagnostics);
    // 游戏被强制结束时退出码非零，租约照常清理副本；两者分别报告。
    std::cout << "game_exited=true\ngame_exit_clean=" << (cleaned.Succeeded() ? "true" : "false")
        << "\nunforced_process_exit=" << (!stopped ? "true" : "false")
        << "\ngame_exit_code_zero=" << (exitKnown && gameExitZero ? "true" : "false")
        << "\nworkspace_cleanup=" << (files.Succeeded() ? "true" : "false") << std::endl;
    const bool missed = std::any_of(events.begin(), events.end(), [](const auto& event) { return !event.done; });
    if (missed) std::cout << "scheduled_events_incomplete=true\n";
    if (exitStarted) std::cout << "normal_exit_result=" << nlohmann::json{
        {"requested",true},{"last_stage",exitStage},{"unforced",!stopped},{"exit_known",exitKnown},
        {"game_exit_zero",gameExitZero && exitKnown}, {"workspace_clean",cleaned.Succeeded() && files.Succeeded()},
        {"confirmation_disposition",exitStage.find("transport_unconfirmed") != std::string::npos
            ? (exitKnown && gameExitZero && !stopped ? "unacknowledged_but_original_game_exited_zero" : "unacknowledged_exit_not_proven")
            : "transport_completed_or_game_already_exited"}}.dump() << std::endl;
    return !inputFailed && !shotFailed && !missed && cleaned.Succeeded() && files.Succeeded() && exitKnown && gameExitZero ? 0 : 1;
}

int RunMatchTest(int argc, wchar_t** argv) {
    namespace Match = War3Map::Match;
    using News = Match::GameHost::News;
    if (argc < 5) return 2;
    Source source{argv[2], argv[3], argv[4]};
    source.hotReload = false;
    std::vector<Match::SeatChoice> choices;
    std::size_t windows = 2, main = Match::GameHost::kNobody;
    double seconds = 60, afterEnd = 0;
    bool graphicsOnlyMain = false, startWithout = false;
    Services::MapTestDisplay display;
    struct Close { double after = 0; std::size_t window = 0; };
    std::vector<Close> closes;
    try {
        for (int index = 5; index < argc; ++index) {
            const std::wstring option = argv[index];
            if (source.Read(option, argc, argv, index)) continue;
            if (option == L"--first-graphics-only") graphicsOnlyMain = true;
            else if (option == L"--start-without-missing") startWithout = true;
            else if (index + 1 >= argc) return 2;
            else if (option == L"--windows") windows = static_cast<std::size_t>(Number(argv[++index]));
            else if (option == L"--main") main = static_cast<std::size_t>(Number(argv[++index]));
            else if (option == L"--seconds") seconds = Number(argv[++index]);
            else if (option == L"--after-end") afterEnd = Number(argv[++index]); // 游戏自己结束以后，窗口再留多久
            else if (option == L"--renderer") {
                const auto renderer = Services::ParseMapTestRenderer(Utf8(argv[++index]));
                if (!renderer) return 2;
                display.renderer = *renderer;
            }
            else if (option == L"--seats") {
                const auto read = Match::ReadChoices(Utf8(argv[++index]));
                if (!read || read->empty()) return 2;
                choices = *read;
            }
            // 第几秒关掉第几个窗口，和点窗口右上角的叉一样。
            else if (option == L"--close-window" && index + 2 < argc) { closes.push_back({Number(argv[index + 1]), static_cast<std::size_t>(Number(argv[index + 2]))}); index += 2; }
            else return 2;
        }
    } catch (const std::exception&) { std::cerr << "MAP_TEST_INPUT_ARGUMENT: invalid numeric argument\n"; return 2; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // 窗口按实际像素摆
    const auto progress = [](std::string_view stage) { std::cout << "stage=" << stage << std::endl; };
    auto prepared = Prepare(source, progress);
    if (!prepared) return 1;
    const auto finish = [&](int code) { Print(prepared->Cleanup().diagnostics); return code; };
    std::optional<Match::LocalMatch> match;
    prepared->artifact.display = display;
    prepared->artifact.openMatch = [&](const Services::MapTestLaunchPlan& plan) {
        using Windows = War3Map::Result<std::vector<War3Map::Runtime::MatchWindow>>;
        Match::LocalMatchRequest request;
        request.map = plan.testMap;
        request.gamePath = Utf8(plan.gameMapCopy.lexically_relative(plan.workingDirectory).wstring());
        request.gameRoot = plan.workingDirectory;
        request.main = main;
        request.author = Match::LanPlayerName();
        request.graphicsOnlyMain = graphicsOnlyMain;
        if (choices.empty()) {
            const auto read = Match::ReadMatchMap(plan.testMap, plan.workingDirectory);
            if (!read.Succeeded()) return Windows{std::nullopt, read.diagnostics};
            choices = Match::UsualChoices(read.value->table, windows);
        }
        request.choices = choices;
        request.areas = Match::ArrangeWindowsOn(nullptr, Match::WindowsIn(choices));
        auto opened = Match::OpenLocalMatch(request);
        if (!opened.Succeeded()) return Windows{std::nullopt, opened.diagnostics};
        match = std::move(*opened.value);
        return Windows::Success(match->windows);
    };
    const auto launched = Script::LaunchMapTest(prepared->artifact, progress);
    Print(launched.diagnostics);
    if (!launched.Succeeded() || !launched.value || !match) return finish(1);
    auto& lease = *launched.value->lease;
    std::cout << "launched=true\nlauncher_pid=" << launched.value->launcherProcessId << "\nport=" << match->server->Port() << std::endl;
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    const auto print = [&](const char* what, nlohmann::json line) { line["elapsed_seconds"] = elapsed(); std::cout << what << '=' << line.dump() << std::endl; };
    constexpr std::array kinds{"arrived", "wrong_map", "started", "loaded", "playing", "left", "slow", "caught_up", "out_of_step", "over"};
    std::map<std::uint32_t, War3Map::Runtime::MatchStage> stages;
    double playing = -1, told = 0, over = -1, refused = -1;
    const auto count = [&] { const auto tally = match->server->Count(); return nlohmann::json{{"steps", tally.steps}, {"compared", tally.compared}, {"apart", tally.apart}, {"last", tally.last}}; };
    while (lease.IsActive() && (over < 0 ? (playing < 0 ? elapsed() < 600 : elapsed() - playing < seconds) : elapsed() - over < afterEnd)) {
        const auto open = lease.MatchWindows();
        for (const auto& window : open) if (const auto [at, fresh] = stages.try_emplace(window.processId, window.stage); fresh || at->second != window.stage) {
            at->second = window.stage;
            RECT place{};
            GetWindowRect(reinterpret_cast<HWND>(static_cast<std::uintptr_t>(window.window)), &place);
            print("window", {{"pid", window.processId}, {"title", window.title}, {"stage", static_cast<unsigned>(window.stage)}, {"rect", {place.left, place.top, place.right, place.bottom}}});
        }
        for (const auto& news : match->server->TakeNews()) {
            nlohmann::json line{{"kind", kinds.at(static_cast<std::size_t>(news.kind))}, {"game_ms", news.at}};
            if (news.player != Match::GameHost::kNobody) line["player"] = match->names.at(news.player);
            if (news.reason) line["reason"] = news.reason;
            if (!news.sides.empty()) line["sides"] = news.sides;
            print("news", std::move(line));
            if (news.kind == News::Kind::Playing) playing = elapsed();
            if (news.kind == News::Kind::Over) over = elapsed();
        }
        // 每个窗口都没能进去，就永远开不了局：等十秒，还是这样就说出来、收场。
        const auto shut = std::ranges::count(stages, War3Map::Runtime::MatchStage::Refused, [](const auto& row) { return row.second; });
        if (static_cast<std::size_t>(shut) < match->windows.size()) refused = -1;
        else if (refused < 0) refused = elapsed();
        else if (elapsed() - refused >= 10) {
            Print({{War3Map::DiagnosticSeverity::Error, "Map.Match", "MATCH_NOBODY_JOINED", "每个窗口都看到了这一局，但都没能进去。魔兽窗口里写着原因。", std::nullopt}});
            break;
        }
        if (startWithout && elapsed() > 60) { startWithout = false; match->server->Start(); }
        if (playing >= 0 && elapsed() - told >= 10) { told = elapsed(); print("match", count()); }
        for (auto close = closes.begin(); close != closes.end();) {
            if (playing < 0 || elapsed() - playing < close->after) { ++close; continue; }
            const auto title = close->window < match->colours.size() ? Match::SeatTitle(match->colours[close->window]) : std::string();
            const auto found = std::ranges::find(open, title, &Script::MapTestMatchWindow::title);
            const bool asked = found != open.end() && PostMessageW(reinterpret_cast<HWND>(static_cast<std::uintptr_t>(found->window)), WM_CLOSE, 0, 0);
            print("close", {{"title", title}, {"asked", asked}});
            close = closes.erase(close);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto tally = match->server->Count();
    print("match", count());
    if (lease.IsActive()) Print(lease.Stop().diagnostics);
    while (lease.IsActive()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    PrintProcessExits(lease);
    const auto cleaned = lease.Cleanup();
    Print(cleaned.diagnostics);
    // partly：打到一半只剩一个窗口，后面没有再比对；unknown：从头就只有一个窗口。
    const auto* step = tally.apart ? "false" : !tally.last ? "unknown" : tally.ToTheEnd() ? "true" : "partly";
    std::cout << "played=" << (playing >= 0 ? "true" : "false") << "\nin_step=" << step
        << "\ncompared_until_ms=" << tally.last * static_cast<std::uint64_t>(Match::GameHost::Setup{}.interval) << std::endl;
    const bool compared = tally.ToTheEnd() || !closes.empty() || match->colours.size() == 1;
    return finish(playing >= 0 && compared && !tally.apart && cleaned.Succeeded() ? 0 : 1);
}

int RunExternalDependenciesStatus(int argc, wchar_t** argv) {
    if (argc > 3) return 2;
    const auto directory = Services::ResolveCliExternalDependenciesDirectory(
        argc == 3 ? std::filesystem::path(argv[2]) : std::filesystem::path{});
    const auto status = Services::QueryExternalDependencies(directory);
    if (!status.Succeeded()) { Print(status.diagnostics); return 1; }
    std::cout << Services::ExternalDependenciesJson(*status.value) << '\n';
    return 0;
}
