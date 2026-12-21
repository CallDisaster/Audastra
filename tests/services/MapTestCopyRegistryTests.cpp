#include "War3MapCore/Services/MapTestCopyRegistry.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <windows.h>

namespace {
using namespace War3Map;
using namespace War3Map::Services;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary); output << text; Require(static_cast<bool>(output), "write fixture");
}
struct Fixture {
    std::filesystem::path root = std::filesystem::temp_directory_path()
        / (L"audastra-测试 副本-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::path registry = root / "test-maps";
    std::filesystem::path run = registry / "11111111-2222-3333-4444-555555555555";
    std::filesystem::path game = root / "game" / "Maps" / "Audastra" / "0123456789abcdef";
    const std::string name = "11111111-2222-3333-4444-555555555555";
    Fixture() {
        Write(run / "prepared" / "test.w3x", "map copy"); Write(run / "notes.txt", "x");
        Write(game / "test.w3x", "map copy"); Write(game.parent_path() / "author.w3x", "author map");
    }
    ~Fixture() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
    MapTestCopyRegistration Registration(MapTestCopyKind kind, std::vector<MapTestCopyProcess> processes) const {
        return {kind, {run, game}, std::move(processes)};
    }
    bool Registered() const { return std::filesystem::exists(registry / (name + ".copies")); }
};
// 已经结束的进程：真实编号配一个对不上的创建时间，等同于编号被系统重用。
MapTestCopyProcess Ended() { auto process = CurrentMapTestProcess(); process.created -= 1; return process; }

void LeftoverCopiesAreRemovedOnceNobodyUsesThem() {
    Fixture f;
    Require(CurrentMapTestProcess().created != 0, "own process is described");
    Require(RegisterMapTestCopies(f.registry, f.name, f.Registration(MapTestCopyKind::Test, {CurrentMapTestProcess()})).Succeeded(), "register");
    auto sweep = SweepMapTestCopies(f.registry);
    Require(sweep.inUse == 1 && sweep.removedFiles == 0 && std::filesystem::exists(f.game / "test.w3x"), "a running process keeps the copies");
    Require(RegisterMapTestCopies(f.registry, f.name, f.Registration(MapTestCopyKind::Test, {Ended()})).Succeeded(), "register again");
    {
        // 游戏还开着地图：其余文件先删，占用的留到下次。
        const HANDLE held = CreateFileW((f.game / "test.w3x").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        Require(held != INVALID_HANDLE_VALUE, "hold the game copy");
        sweep = SweepMapTestCopies(f.registry);
        CloseHandle(held);
        Require(sweep.inUse == 1 && sweep.removedRuns == 0 && f.Registered() && std::filesystem::exists(f.game / "test.w3x"), "an open copy is kept");
        Require(!std::filesystem::exists(f.run), "the unused directory is gone");
    }
    sweep = SweepMapTestCopies(f.registry);
    Require(sweep.removedRuns == 1 && !f.Registered() && !std::filesystem::exists(f.game), "the next sweep finishes the job");
    Require(std::filesystem::exists(f.game.parent_path() / "author.w3x"), "the author's map next to it is untouched");
}

void ChangedOrForeignFilesStay() {
    Fixture f;
    Require(RegisterMapTestCopies(f.registry, f.name, f.Registration(MapTestCopyKind::Test, {Ended()})).Succeeded(), "register");
    Write(f.run / "prepared" / "later.txt", "added afterwards");
    std::filesystem::remove(f.game / "test.w3x"); Write(f.game / "test.w3x", "replaced by someone");
    const auto sweep = SweepMapTestCopies(f.registry);
    Require(sweep.changed == 1 && sweep.removedRuns == 0 && f.Registered(), "changes are reported and the registration stays");
    Require(std::filesystem::exists(f.game / "test.w3x") && std::filesystem::exists(f.run / "prepared" / "later.txt"), "unregistered content stays");
    Require(!std::filesystem::exists(f.run / "prepared" / "test.w3x"), "the unchanged copy itself is removed");
}

void PreparedCopiesWaitForTheirGrace() {
    Fixture f;
    Require(RegisterMapTestCopies(f.registry, f.name, f.Registration(MapTestCopyKind::Prepared, {Ended()})).Succeeded(), "register");
    Require(SweepMapTestCopies(f.registry).inUse == 1 && std::filesystem::exists(f.game / "test.w3x"), "a fresh prepared copy is kept");
    const auto later = std::chrono::system_clock::now() + kPreparedCopyGrace + std::chrono::minutes(1);
    Require(SweepMapTestCopies(f.registry, later).removedRuns == 1 && !std::filesystem::exists(f.run), "removed after the grace period");
}

void OnlyTestDirectoriesAreAccepted() {
    Fixture f;
    const auto outside = f.root / "documents"; Write(outside / "keep.txt", "keep");
    Require(!RegisterMapTestCopies(f.registry, f.name, {MapTestCopyKind::Test, {outside}, {}}).Succeeded(), "other directories are refused");
    Require(!RegisterMapTestCopies(f.registry, f.name, {MapTestCopyKind::Test, {f.game.parent_path()}, {}}).Succeeded(), "the shared parent is refused");
    Require(!RegisterMapTestCopies(f.registry, "..", {MapTestCopyKind::Test, {f.run}, {}}).Succeeded(), "a path is not a run name");
    Require(RegisterMapTestCopies(f.registry, f.name, f.Registration(MapTestCopyKind::Test, {Ended()})).Succeeded(), "register");
    const auto file = f.registry / (f.name + ".copies");
    std::string text; { std::ifstream input(file, std::ios::binary); text.assign(std::istreambuf_iterator<char>(input), {}); }
    // 没写完的登记（少了结尾）不当成完整清单。
    { std::ofstream output(file, std::ios::binary | std::ios::trunc); output << text.substr(0, text.size() - 4); }
    Require(SweepMapTestCopies(f.registry).changed == 1 && std::filesystem::exists(f.run / "notes.txt"), "a truncated registration deletes nothing");
    // 登记被改成指向别处也不删。
    auto forged = text; const auto at = forged.find("notes.txt");
    forged.replace(at, 9, "..\\..\\documents\\keep.txt");
    { std::ofstream output(file, std::ios::binary | std::ios::trunc); output << forged; }
    Require(SweepMapTestCopies(f.registry).changed == 1 && std::filesystem::exists(outside / "keep.txt"), "a forged path deletes nothing");
    ForgetMapTestCopies(f.registry, f.name);
    Require(!f.Registered() && SweepMapTestCopies(f.registry).registrations == 0, "forgotten");
}
} // namespace

int main() {
    try {
        LeftoverCopiesAreRemovedOnceNobodyUsesThem();
        ChangedOrForeignFilesStay();
        PreparedCopiesWaitForTheirGrace();
        OnlyTestDirectoriesAreAccepted();
        std::cout << "map test copy registry tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
