// 打开着的图从内存答（OpenForEditing）：不占着地图文件，别的程序怎么改写、替换它都行；
// 文件变了以后，手里的内容还是打开时的那一份，照样存得出来。
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/ProjectSaveControl.h"
#include "War3MapCore/Workspace.h"
#include "support/PlacedArchive.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace War3Map;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename T>
void RequireSuccess(const Result<T>& result, const std::string& context) {
    if (result.Succeeded()) return;
    std::string text = context;
    for (const auto& item : result.diagnostics) text += " | " + item.code + ": " + item.message;
    throw std::runtime_error(text);
}

std::string Code(const std::vector<Diagnostic>& diagnostics) {
    return diagnostics.empty() ? std::string{} : diagnostics.front().code;
}

class TempDirectory {
public:
    TempDirectory() {
        static std::atomic<unsigned> sequence{0};
        path_ = std::filesystem::temp_directory_path() / ("Forge-archive-snapshot-" + std::to_string(GetCurrentProcessId())
            + "-" + std::to_string(GetTickCount64()) + "-" + std::to_string(sequence.fetch_add(1)));
        Require(std::filesystem::create_directories(path_), "temporary directory");
    }
    ~TempDirectory() { std::error_code error; std::filesystem::remove_all(path_, error); }
    const std::filesystem::path& Path() const { return path_; }
private:
    std::filesystem::path path_;
};

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

std::vector<std::byte> Prefix() {
    std::vector<std::byte> result(512, std::byte{0x3C});
    std::copy_n(Bytes("HM3W").begin(), 4, result.begin());
    return result;
}

std::vector<MapArchiveMember> Members() {
    return {{"war3map.wtg", Bytes("first-wtg")}, {"war3map.wct", Bytes("first-wct")}, {"war3map.j", Bytes("first-script")},
        {"war3map.w3e", Bytes("first-terrain")}, {"Textures\\Rock.blp", Bytes("first-texture")}, {"empty.txt", {}}};
}

std::filesystem::path WriteMap(const std::filesystem::path& path, const std::vector<MapArchiveMember>& members) {
    RequireSuccess(WriteVerifiedArchive(path, members, Prefix()), "write fixture");
    return path;
}

MapArchiveSession OpenSnapshot(const std::filesystem::path& path) {
    auto opened = MapArchiveSession::OpenForEditing(path);
    RequireSuccess(opened, "open fixture");
    return std::move(*opened.value);
}

// 另一个编辑器存图的几种写法。返回系统错误，0 是成功。
struct OutsideSave {
    const char* name;
    DWORD (*run)(const std::filesystem::path& map, const std::filesystem::path& other);
};
const std::array kOutsideSaves{
    OutsideSave{"改名换上去", [](const auto& map, const auto& other) -> DWORD {
        return MoveFileExW(other.c_str(), map.c_str(), MOVEFILE_REPLACE_EXISTING) ? 0 : GetLastError(); }},
    OutsideSave{"系统替换", [](const auto& map, const auto& other) -> DWORD {
        return ReplaceFileW(map.c_str(), other.c_str(), nullptr, 0, nullptr, nullptr) ? 0 : GetLastError(); }},
    OutsideSave{"先删再改名", [](const auto& map, const auto& other) -> DWORD {
        return DeleteFileW(map.c_str()) && MoveFileExW(other.c_str(), map.c_str(), 0) ? 0 : GetLastError(); }},
    OutsideSave{"复制盖上去", [](const auto& map, const auto& other) -> DWORD {
        return CopyFileW(other.c_str(), map.c_str(), FALSE) ? 0 : GetLastError(); }},
    OutsideSave{"直接改写", [](const auto& map, const auto& other) -> DWORD {
        std::ifstream input(other, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const HANDLE file = CreateFileW(map.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, TRUNCATE_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return GetLastError();
        DWORD written = 0;
        const BOOL done = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        const auto error = done && written == bytes.size() ? 0 : GetLastError();
        CloseHandle(file);
        return error; }},
};

void TestOutsideSavesAreNotHeldUp() {
    for (const auto& way : kOutsideSaves) {
        TempDirectory directory;
        const auto map = WriteMap(directory.Path() / "map.w3x", Members());
        auto changed = Members();
        for (auto& member : changed) if (!member.data.empty()) member.data[0] = std::byte{'2'};
        // 复制会把来源的时间一起带过去：两张图一样大，又写在同一个时钟刻度里，盖上去以后就看不出换过。
        Sleep(50);
        const auto other = WriteMap(directory.Path() / "other.w3x", changed);
        const auto owner = std::make_shared<const MapArchiveSession>(OpenSnapshot(map));
        const auto copy = *owner;
        const auto terrain = owner->FreezeTerrainReadSource(owner);
        RequireSuccess(terrain, "freeze the terrain inputs");
        const auto minimap = owner->FreezeMinimapSnapshot();
        RequireSuccess(minimap, "freeze the minimap inputs");
        Require(owner->CapturesAreFixed() && terrain.value->CapturesAreFixed() && minimap.value->CapturesAreFixed()
            && !owner->HasSourceCaptureLease() && !terrain.value->HasSourceCaptureLease(), "everything taken from the map is fixed without a handle");
        Require(owner->SourceLooksUntouched() && owner->LookAtSource() == SourceFileState::Opened, "nobody touched the file yet");
        Require(MapArchiveSession(copy).PinSourceForExactCaptures().Succeeded(), "pinning is not needed and not refused");
        // 这时手里有会话、它的副本和两份冻结的只读来源。文件时间只精确到十几毫秒，别的程序不会来得这么快。
        Sleep(50);
        const auto error = way.run(map, other);
        Require(error == 0, std::string(way.name) + " 被拦住了，系统错误 " + std::to_string(error));
        const auto now = MapArchiveSession::Open(map);
        RequireSuccess(now, "the other program's map can be read");
        Require(now.value->ReadMember("war3map.j").value == std::optional(Bytes("2irst-script")), "the file really holds the other content");
        const auto seen = owner->LookAtSource();
        Require(!owner->SourceLooksUntouched() && seen == SourceFileState::Changed
            && LookAtMapFile(map, now.value->SourceSha256()) == SourceFileState::Opened,
            "the change is seen: " + std::string(way.name) + ", state " + std::to_string(static_cast<int>(seen)));
        // 工程文件和恢复点的基线就取这一份，逐字节是打开时的文件。
        Require(owner->OpenedBytes() && copy.OpenedBytes() == owner->OpenedBytes() && Sha256(*owner->OpenedBytes()).value == owner->SourceSha256()
            && !now.value->OpenedBytes(), "the opened file is kept byte for byte");

        const std::array<std::string, 4> names{"war3map.j", "textures/ROCK.blp", "empty.txt", "absent.mdx"};
        for (const auto* session : {owner.get(), &copy}) {
            const auto captured = session->CaptureExactMembers(names);
            RequireSuccess(captured, "capture after the outside save");
            const auto& members = *captured.value;
            Require(members[0].present && members[0].bytes == Bytes("first-script") && members[1].name == names[1]
                && members[1].bytes == Bytes("first-texture") && members[2].present && members[2].bytes.empty() && !members[3].present,
                "answers stay those of the opened map, in the asked order");
            Require(session->ReadExactMember("war3map.w3e").value->bytes == Bytes("first-terrain")
                && !session->ReadExactMember("absent.mdx").value->present && session->OpenedDirectoryLacks("absent.mdx")
                && session->VerifyCaptureSource().Succeeded(), "single reads agree");
            Require(!session->VerifySourceUnchanged().Succeeded(), "the check of the file itself still tells the truth");
        }
        const auto described = owner->DescribeExactMemberIdentities(owner->SourceSha256(), names);
        RequireSuccess(described, "identities after the outside save");
        Require(described.value->members[0].sha256 == Sha256Text("first-script").value, "identities are those of the opened map");
        const std::array<std::string, 2> inputs{"war3map.w3e", "Textures/Rock.blp"};
        for (const auto* frozen : {&*terrain.value, &*minimap.value}) {
            const auto captured = frozen->CaptureExactMembers(inputs);
            RequireSuccess(captured, "frozen inputs after the outside save");
            Require((*captured.value)[0].bytes == Bytes("first-terrain") && (*captured.value)[1].bytes == Bytes("first-texture"),
                "frozen inputs keep the opened content, textures included");
            Require(!frozen->CaptureExactMembers(std::array{std::string("war3map.j")}).Succeeded()
                && !frozen->ReadMember("war3map.j").Succeeded(), "frozen inputs still refuse the script");
            Require(frozen->VerifyCaptureSource().Succeeded(), "frozen inputs stay usable");
        }
        Require(!minimap.value->HasMember("war3map.j") && minimap.value->Members().size() == 1, "the minimap copy lists only its own members");
        // 存到别处：全是打开时的内容加上自己的修改，不掺进别人的。
        const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("our-edit")}};
        const auto written = owner->SaveCandidate(directory.Path() / "candidate.w3x", edits, std::array{std::string("empty.txt")});
        RequireSuccess(written, "save elsewhere after the outside save");
        const auto candidate = MapArchiveSession::Open(directory.Path() / "candidate.w3x");
        RequireSuccess(candidate, "read the candidate");
        Require(candidate.value->Members().size() == Members().size() - 1 && std::ranges::equal(candidate.value->Prefix(), owner->Prefix())
            && candidate.value->ReadMember("war3map.j").value == std::optional(Bytes("our-edit"))
            && candidate.value->ReadMember("war3map.w3e").value == std::optional(Bytes("first-terrain"))
            && candidate.value->ReadMember("Textures\\Rock.blp").value == std::optional(Bytes("first-texture")), "our content only");
        Require(owner->PreflightSave(edits).Succeeded(), "the same check without writing");
    }
}

// 别人存完又改回了原样，或者从备份拷了回来：内容和打开时一样，照常写回，不用问。
void TestSameContentInAnotherFile() {
    TempDirectory directory;
    const auto map = WriteMap(directory.Path() / "map.w3x", Members());
    std::filesystem::copy_file(map, directory.Path() / "backup.w3x");
    const auto session = OpenSnapshot(map);
    Require(MoveFileExW((directory.Path() / "backup.w3x").c_str(), map.c_str(), MOVEFILE_REPLACE_EXISTING) != 0, "put the copy back");
    Require(!session.SourceLooksUntouched() && session.LookAtSource() == SourceFileState::Opened, "another file with the opened content");
    InPlaceSaveOptions options;
    options.backupDirectory = directory.Path() / "backups";
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("our-edit")}};
    const auto saved = session.SaveInPlace(edits, {}, options);
    RequireSuccess(saved, "write back without a question");
    const auto next = session.AfterSave(saved.value->written, edits, {});
    RequireSuccess(next, "go on from the written map");
    Require(next.value->SourceLooksUntouched() && next.value->LookAtSource() == SourceFileState::Opened
        && next.value->ReadMember("war3map.w3e").value == std::optional(Bytes("first-terrain")), "the written file is the new baseline");
    // 不从内存答的会话仍然只认原来的那个文件。
    const auto strict = MapArchiveSession::Open(map);
    RequireSuccess(strict, "open again");
    std::filesystem::copy_file(map, directory.Path() / "backup.w3x");
    Require(MoveFileExW((directory.Path() / "backup.w3x").c_str(), map.c_str(), MOVEFILE_REPLACE_EXISTING) != 0, "put another copy back");
    Require(Code(strict.value->SaveInPlace(edits, {}, options).diagnostics) == "SOURCE_REPLACED"
        && Code(strict.value->SaveCandidate(directory.Path() / "strict.w3x", edits).diagnostics) == "SOURCE_REPLACED", "a strict session is as strict as before");
    options.replaceChanged = true;
    Require(!strict.value->SaveInPlace(edits, {}, options).Succeeded(), "it cannot replace a changed file either");
}

void TestLimitsAreKept() {
    TempDirectory directory;
    const auto session = OpenSnapshot(WriteMap(directory.Path() / "map.w3x", Members()));
    const std::array<std::string, 2> names{"war3map.j", "war3map.w3e"};
    ArchiveExactMemberLimits limits;
    limits.memberBytes = 11;
    Require(Code(session.CaptureExactMembers(names, limits).diagnostics) == "FILE_READ_BUDGET_EXCEEDED", "one member over its limit");
    limits = {}; limits.totalBytes = 20;
    Require(Code(session.CaptureExactMembers(names, limits).diagnostics) == "FILE_READ_BUDGET_EXCEEDED", "the sum over its limit");
    limits.totalBytes = 25;
    RequireSuccess(session.CaptureExactMembers(names, limits), "exactly the limit");
    Require(!session.CaptureExactMembers(std::array{std::string("a/b"), std::string("A\\B")}).Succeeded()
        && !session.CaptureExactMembers(std::array{std::string("(listfile)")}).Succeeded(), "names are checked as before");
    ProjectSaveControl cancelled;
    Require(cancelled.RequestCancellation() && !MapArchiveSession(session).PinSourceForExactCaptures(&cancelled).Succeeded(), "cancelling still counts");
}

// 文件清单里没写的文件：打开时的那份归档整个留在内存里，来源以后怎么变都读得到，也存得出来。
void TestUnlistedMembersAreKept() {
    TempDirectory directory;
    const auto map = PlacedArchive::PlaceArchive(directory.Path() / "map.w3x", {{"known.bin", Bytes("listed")}, {"secret.bin", Bytes("not-listed")},
        {"(listfile)", Bytes("known.bin\r\n")}, {"#hash", {}}, {"#blocks", {}}});
    const auto session = OpenSnapshot(map);
    Require(session.HasOpaqueMembers(), "the fixture has a file without a name");
    const std::array<std::string, 3> names{"secret.bin", "known.bin", "absent.bin"};
    const auto captured = session.CaptureExactMembers(names);
    RequireSuccess(captured, "capture while the file is unchanged");
    Require((*captured.value)[0].bytes == Bytes("not-listed") && (*captured.value)[1].bytes == Bytes("listed") && !(*captured.value)[2].present,
        "both sources are put together in the asked order");
    Require(!session.OpenedDirectoryLacks("secret.bin") && !session.HasMember("secret.bin"), "it is known to exist without a listed name");
    ArchiveExactMemberLimits limits;
    limits.totalBytes = 15;
    Require(!session.CaptureExactMembers(names, limits).Succeeded(), "both sources share one limit");

    const auto minimap = session.FreezeMinimapSnapshot();
    RequireSuccess(minimap, "freeze the minimap inputs");

    const auto other = WriteMap(directory.Path() / "other.w3x", {{"secret.bin", Bytes("someone-elses")}});
    Require(MoveFileExW(other.c_str(), map.c_str(), MOVEFILE_REPLACE_EXISTING) != 0, "nothing holds the file");
    const auto again = session.CaptureExactMembers(names);
    RequireSuccess(again, "capture after the outside save");
    Require((*again.value)[0].bytes == Bytes("not-listed") && (*again.value)[1].bytes == Bytes("listed") && !(*again.value)[2].present
        && session.ReadExactMember("SECRET.bin").value->bytes == Bytes("not-listed"), "the opened files, not the other map's");
    // 存得出来，认不出名字的那个也在里面。
    const std::vector<MemberReplacement> edits{{"known.bin", Bytes("our-edit")}};
    const auto written = session.SaveCandidate(directory.Path() / "candidate.w3x", edits);
    RequireSuccess(written, "save although the opened file is gone");
    {
        const auto archive = Mpq::MpqArchive::OpenReadOnly(directory.Path() / "candidate.w3x");
        RequireSuccess(archive, "read the candidate");
        Require(archive.value->ReadFile("secret.bin").value == std::optional(Bytes("not-listed"))
            && archive.value->ReadFile("known.bin").value == std::optional(Bytes("our-edit")), "the unnamed file of the opened map is kept");
    }
    // 保存以后接着用的会话也一样。
    const auto next = session.AfterSave(*written.value, edits, {});
    RequireSuccess(next, "go on from the written map");
    std::filesystem::remove(directory.Path() / "candidate.w3x");
    Require(next.value->AnswersFromSnapshot() && next.value->ReadExactMember("secret.bin").value->bytes == Bytes("not-listed")
        && next.value->SaveCandidate(directory.Path() / "candidate.w3x", {}).Succeeded(), "the next session keeps them as well");
    // 不从内存答的会话，来源变了就存不出来。
    const auto strict = MapArchiveSession::Open(directory.Path() / "candidate.w3x");
    RequireSuccess(strict, "open the candidate");
    const auto another = WriteMap(directory.Path() / "another.w3x", {{"secret.bin", Bytes("someone-elses")}});
    Require(MoveFileExW(another.c_str(), (directory.Path() / "candidate.w3x").c_str(), MOVEFILE_REPLACE_EXISTING) != 0, "replace it as well");
    Require(Code(strict.value->SaveCandidate(directory.Path() / "strict.w3x", edits).diagnostics) == "SOURCE_REPLACED", "a strict session does not write");
}

// 建不了会话的图（没有文件清单）只能看，同样不占着文件，看到的始终是打开时的那一份。
void TestViewOnlyMapIsNotHeld() {
    TempDirectory directory;
    const auto map = PlacedArchive::PlaceArchive(directory.Path() / "map.w3x", {{"war3map.j", Bytes("first-script")}, {"#hash", {}}, {"#blocks", {}}});
    Require(!MapArchiveSession::OpenForEditing(map).Succeeded(), "there is no list of files");
    const auto view = MpqWorkspace::OpenReadOnly(map);
    RequireSuccess(view, "open for viewing");
    const auto sha = view.value->SourceSha256();
    Require(sha == Sha256File(map).value && view.value->ReadMember("war3map.j", 100).value == std::optional(Bytes("first-script")), "the content of the file");
    for (const auto& way : kOutsideSaves) {
        std::filesystem::remove(directory.Path() / "other.w3x"); // 有的写法用完还留在旁边
        const auto other = WriteMap(directory.Path() / "other.w3x", Members());
        const auto error = way.run(map, other);
        Require(error == 0, std::string(way.name) + " 被拦住了，系统错误 " + std::to_string(error));
        Require(view.value->SourceSha256() == sha
            && view.value->ReadMember("war3map.j", 100).value == std::optional(Bytes("first-script")), "still the opened content");
    }
    Require(view.value->ExtractMapData(directory.Path() / "view").Succeeded(), "extract the opened content");
    // 能编辑的图也一样取得出来，清单没写的同样取到，缺的只说一声。
    const auto listed = PlacedArchive::PlaceArchive(directory.Path() / "listed.w3x", {{"war3map.w3i", Bytes("info")}, {"war3map.w3u", Bytes("units")},
        {"(listfile)", Bytes("war3map.w3i\r\n")}, {"#hash", {}}, {"#blocks", {}}});
    const auto session = OpenSnapshot(listed);
    std::filesystem::remove(listed);
    const auto extracted = MpqWorkspace::ExtractMapData(session, directory.Path() / "session");
    Require(extracted.Succeeded(), "extract from the session");
    const auto file = [&](const char* name) { return Sha256File(directory.Path() / "session" / "map" / name).value; };
    Require(file("war3map.w3i") == Sha256Text("info").value && file("war3map.w3u") == Sha256Text("units").value
        && file("(listfile)") == Sha256Text("war3map.w3i\r\n").value && !std::filesystem::exists(directory.Path() / "session" / "map" / "war3map.wtg")
        && std::ranges::count(extracted.diagnostics, std::string("FILE_ABSENT"), &Diagnostic::code) == 10, "all standard files that exist");
}

// 分段位置写得不规整的文件，游戏读得了，我们也读得了；没动过的，保存以后原始内容一个字节都不变。
void TestLooseFilesOpenAndAreKept() {
    TempDirectory directory;
    const auto text = Bytes("loose-abilities");
    // 表里两个位置，后面空 4 个字节才是内容，末尾再多 3 个字节。
    std::vector<std::byte> raw(12, std::byte{0xEE});
    const auto put = [&raw](std::size_t at, std::size_t value) { for (int i = 0; i < 4; ++i) raw[at + i] = static_cast<std::byte>(value >> (8 * i)); };
    put(0, raw.size()); put(4, raw.size() + text.size());
    raw.insert(raw.end(), text.begin(), text.end()); raw.insert(raw.end(), 3, std::byte{0xDD});
    const Mpq::MpqRawBlock block{raw, static_cast<std::uint32_t>(text.size()),
        Mpq::kFileExists | Mpq::kFileCompress | Mpq::kFileSectorCrc, Mpq::kMpqWriterSectorSize};
    const auto map = directory.Path() / "map.w3x";
    const std::vector<Mpq::MpqBuildFile> files{{"war3map.j", Bytes("first-script"), true, std::nullopt}, {"war3map.w3a", {}, false, block}};
    Require(Mpq::WriteMpqArchive(map, files).Succeeded(), "write a map with a loosely written file");
    auto session = MapArchiveSession::OpenForEditing(map);
    RequireSuccess(session, "the map opens for editing");
    Require(session.value->ReadMember("war3map.w3a").value == std::optional(text), "its content is read");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("our-edit")}};
    RequireSuccess(session.value->SaveCandidate(directory.Path() / "copy.w3x", edits), "save as");
    InPlaceSaveOptions options; options.backupDirectory = directory.Path() / "backups";
    RequireSuccess(session.value->SaveInPlace(edits, {}, options), "save");
    for (const auto& saved : {directory.Path() / "copy.w3x", map}) {
        const auto archive = Mpq::MpqArchive::OpenReadOnly(saved);
        RequireSuccess(archive, "open the saved map");
        const auto kept = archive.value->ReadRawBlock("war3map.w3a");
        Require(kept.Succeeded() && kept.value->bytes == raw && kept.value->flags == block.flags, "the stored bytes stay as they were");
        Require(archive.value->ReadFile("war3map.w3a").value == std::optional(text)
            && archive.value->ReadFile("war3map.j").value == std::optional(Bytes("our-edit")), "old and new content");
    }
}

// 只能看的图：清单坏了，或者某个文件读不出来，别的照样取得出来，并写明是哪个文件。
void TestUnreadableFilesDoNotBlockViewing() {
    TempDirectory directory;
    constexpr auto packed = Mpq::kFileExists | Mpq::kFileCompress; // 内容只有几个字节，连扇区表都装不下
    const auto extract = [&](const std::filesystem::path& map) {
        const auto view = MpqWorkspace::OpenReadOnly(map);
        RequireSuccess(view, "open for viewing");
        const auto folder = directory.Path() / (map.stem().string() + "-out");
        const auto status = view.value->ExtractMapData(folder);
        Require(status.Succeeded() && Sha256File(folder / "map" / "war3map.w3i").value == Sha256Text("info").value, "the other files are there");
        return status;
    };
    const auto broken = PlacedArchive::PlaceArchive(directory.Path() / "broken.w3x", {{"war3map.w3i", Bytes("info")}, {"war3map.w3a", Bytes("????"), packed},
        {"(listfile)", Bytes("war3map.w3i\r\nwar3map.w3a\r\n")}, {"#hash", {}}, {"#blocks", {}}});
    const auto refused = MapArchiveSession::OpenForEditing(broken);
    Require(!refused.Succeeded() && Code(refused.diagnostics) == "SECTOR_OFFSET_INVALID"
        && refused.diagnostics.front().message.find("war3map.w3a") != std::string::npos, "saving would lose the file, so the map is only for viewing");
    const auto told = extract(broken);
    Require(std::ranges::count(told.diagnostics, std::string("MAP_FILE_UNREADABLE"), &Diagnostic::code) == 1
        && std::ranges::any_of(told.diagnostics, [](const auto& item) { return item.message.find("war3map.w3a") != std::string::npos
            && item.severity == DiagnosticSeverity::Warning; }), "it names the file");
    const auto list = PlacedArchive::PlaceArchive(directory.Path() / "list.w3x", {{"war3map.w3i", Bytes("info")},
        {"(listfile)", Bytes("????"), packed}, {"#hash", {}}, {"#blocks", {}}});
    Require(Code(MapArchiveSession::OpenForEditing(list).diagnostics) == "LISTFILE_UNREADABLE", "the list of files is damaged");
    Require(std::ranges::none_of(extract(list).diagnostics, [](const auto& item) { return item.severity != DiagnosticSeverity::Info; }),
        "the damaged list was named when opening");
    // 清单没写、又读不出来的：能编辑的那条路说得出是哪个文件，由界面退到只能看。
    const auto hidden = PlacedArchive::PlaceArchive(directory.Path() / "hidden.w3x", {{"war3map.w3i", Bytes("info")}, {"war3map.w3a", Bytes("????"), packed},
        {"(listfile)", Bytes("war3map.w3i\r\n")}, {"#hash", {}}, {"#blocks", {}}});
    const auto status = MpqWorkspace::ExtractMapData(OpenSnapshot(hidden), directory.Path() / "hidden-out");
    Require(!status.Succeeded() && std::ranges::any_of(status.diagnostics, [](const auto& item) {
        return item.severity == DiagnosticSeverity::Error && item.message.find("war3map.w3a") != std::string::npos; }), "an unlisted damaged file is named too");
    extract(hidden);
}

void TestLostAndPutBack() {
    TempDirectory directory;
    const auto map = WriteMap(directory.Path() / "map.w3x", Members());
    const auto session = OpenSnapshot(map);
    std::filesystem::remove(map);
    Require(!session.SourceLooksUntouched() && session.LookAtSource() == SourceFileState::Missing, "the file is gone");
    RequireSuccess(session.SaveCandidate(directory.Path() / "again.w3x", {}), "write the opened content again although the file is gone");
    const auto reread = MapArchiveSession::Open(directory.Path() / "again.w3x");
    RequireSuccess(reread, "read the copy");
    Require(reread.value->Members().size() == Members().size(), "no file is missing");
    for (const auto& member : Members())
        Require(reread.value->ReadMember(member.name).value == std::optional(member.data), "same content: " + member.name);
    InPlaceSaveOptions options;
    options.backupDirectory = directory.Path() / "backups";
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("our-edit")}};

    // 别的编辑器存过的图：没说可以换就不动；说了，先备份它现在的内容，再换成我们的。
    const auto outside = WriteMap(map, {{"war3map.j", Bytes("their-script")}, {"theirs.txt", Bytes("their-file")}});
    const auto outsideSha = Sha256File(outside);
    Require(Code(session.SaveInPlace(edits, {}, options).diagnostics) == "SOURCE_REPLACED" && Sha256File(map).value == outsideSha.value,
        "the other program's map is not replaced unasked");
    options.replaceChanged = true;
    const auto saved = session.SaveInPlace(edits, {}, options);
    RequireSuccess(saved, "write ours over the changed map");
    Require(saved.value->written.path == map.lexically_normal() && Sha256File(saved.value->backup).value == outsideSha.value,
        "their version is in the backup, byte for byte");
    const auto next = session.AfterSave(saved.value->written, edits, {});
    RequireSuccess(next, "go on from the written map");
    Require(next.value->OpenedBytes() && Sha256(*next.value->OpenedBytes()).value == saved.value->written.sha256, "the written file is kept from now on");
    Require(next.value->AnswersFromSnapshot() && next.value->VerifySourceUnchanged().Succeeded()
        && next.value->ReadMember("war3map.j").value == std::optional(Bytes("our-edit"))
        && next.value->ReadMember("war3map.w3e").value == std::optional(Bytes("first-terrain")) && !next.value->HasMember("theirs.txt"),
        "the map holds our content plus the edit");
    for (const auto& entry : std::filesystem::directory_iterator(directory.Path()))
        Require(!entry.path().filename().wstring().starts_with(L"."), "no temporary file is left: " + entry.path().filename().string());

    // 要写回的文件正被别人拿着写：不写，也不动它。
    const HANDLE busy = CreateFileW(map.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Require(busy != INVALID_HANDLE_VALUE, "another program holds the map");
    Require(session.LookAtSource() == SourceFileState::Busy, "nothing can be said about a busy map");
    const auto refused = session.SaveInPlace(edits, {}, options);
    const auto elsewhere = session.SaveCandidate(directory.Path() / "elsewhere.w3x", edits);
    CloseHandle(busy);
    RequireSuccess(elsewhere, "saving elsewhere does not need the busy map");
    Require(!refused.Succeeded() && Code(refused.diagnostics) == "SOURCE_LEASE_FAILED", "a busy map is left alone");
    Require(Sha256File(map).value == std::optional(saved.value->written.sha256), "nothing was written");
}

// 原来的文件没有了，写回就是在原处重新写一份，没有要备份的；文件夹也没有了才写不回去。
void TestWriteBackWhereTheFileWas() {
    TempDirectory directory;
    std::filesystem::create_directory(directory.Path() / "maps");
    const auto map = WriteMap(directory.Path() / "maps" / "map.w3x", Members());
    const auto session = OpenSnapshot(map);
    const auto strict = MapArchiveSession::Open(map);
    RequireSuccess(strict, "open again");
    InPlaceSaveOptions options;
    options.backupDirectory = directory.Path() / "backups";
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("our-edit")}};
    std::filesystem::remove(map);
    Require(Code(strict.value->SaveInPlace(edits, {}, options).diagnostics) == "SOURCE_LEASE_FAILED" && !std::filesystem::exists(map),
        "a strict session has nothing to write back to");
    const auto saved = session.SaveInPlace(edits, {}, options);
    RequireSuccess(saved, "write the map where it was");
    Require(saved.value->written.path == map.lexically_normal() && saved.value->backup.empty() && saved.value->prunedBackups.empty()
        && Sha256File(map).value == std::optional(saved.value->written.sha256), "nothing was there to be kept");
    const auto next = session.AfterSave(saved.value->written, edits, {});
    RequireSuccess(next, "go on from the written map");
    Require(next.value->SourceLooksUntouched() && next.value->ReadMember("war3map.j").value == std::optional(Bytes("our-edit"))
        && next.value->ReadMember("war3map.w3e").value == std::optional(Bytes("first-terrain")), "our content plus the edit");
    std::filesystem::remove_all(directory.Path() / "maps");
    Require(session.LookAtSource() == SourceFileState::Missing && Code(session.SaveInPlace(edits, {}, options).diagnostics) == "SOURCE_LEASE_FAILED"
        && !std::filesystem::exists(directory.Path() / "maps"), "the folder is gone as well");
}
} // namespace

int main() {
    try {
        TestOutsideSavesAreNotHeldUp();
        TestLimitsAreKept();
        TestUnlistedMembersAreKept();
        TestViewOnlyMapIsNotHeld();
        TestLooseFilesOpenAndAreKept();
        TestUnreadableFilesDoNotBlockViewing();
        TestSameContentInAnotherFile();
        TestLostAndPutBack();
        TestWriteBackWhereTheFileWas();
        std::cout << "map archive snapshot tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
