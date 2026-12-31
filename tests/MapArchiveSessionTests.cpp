#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/DiagnosticTrace.h"
#include "War3MapCore/IO/FileHolders.h"
#include "War3MapCore/ProjectSaveControl.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "support/PlacedArchive.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <ranges>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>

namespace {

using namespace War3Map;
using PlacedArchive::PlaceArchive;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename T>
void RequireSuccess(const Result<T>& result, const std::string& context) {
    if (result.Succeeded()) return;
    std::string diagnostic = context;
    for (const auto& item : result.diagnostics) diagnostic += " | " + item.code + ": " + item.message;
    throw std::runtime_error(diagnostic);
}

class TempDirectory {
public:
    explicit TempDirectory(const std::filesystem::path& parent = std::filesystem::temp_directory_path()) {
        static std::atomic<unsigned> sequence{0};
        path_ = parent / ("Forge-archive-session-"
            + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64())
            + "-" + std::to_string(sequence.fetch_add(1)));
        Require(std::filesystem::create_directories(path_), "temporary directory");
    }
    ~TempDirectory() { std::error_code ec; std::filesystem::remove_all(path_, ec); }
    const std::filesystem::path& Path() const { return path_; }
private:
    std::filesystem::path path_;
};

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

std::vector<std::byte> ReadBytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    Require(file.good(), "read fixture bytes");
    const auto size = file.tellg();
    Require(size >= 0, "fixture size");
    std::vector<std::byte> result(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!result.empty()) file.read(reinterpret_cast<char*>(result.data()), static_cast<std::streamsize>(size));
    Require(file.good(), "complete fixture read");
    return result;
}

std::vector<std::byte> Prefix() {
    std::vector<std::byte> result(1024, std::byte{0xC4});
    std::memcpy(result.data(), "HM3W", 4);
    return result;
}

std::vector<MapArchiveMember> Members() {
    return {{"war3map.wtg", Bytes("original-wtg")}, {"war3map.wct", Bytes("original-wct")},
        {"war3map.j", Bytes("existing-script")}, {"unknown/opaque.bin", {std::byte{0}, std::byte{0xFF}, std::byte{0x91}}},
        {"imports/empty.bin", {}}};
}

std::filesystem::path CreateSource(const TempDirectory& directory) {
    const auto path = directory.Path() / "source.w3x";
    const auto written = WriteVerifiedArchive(path, Members(), Prefix());
    RequireSuccess(written, "write original fixture");
    return path;
}

void RequireNoTemporary(const std::filesystem::path& directory) {
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        Require(!entry.path().filename().wstring().starts_with(L".forge-candidate-"), "failed save leaked its temporary file");
    }
}

// 主脚本可以有 128 MiB：平时的默认读取额度不变，明说要读这么大时读得出来，再大才拒绝。
void TestWholeLargeScriptCanBeCaptured() {
    TempDirectory directory;
    const auto path = directory.Path() / "large-script.w3x";
    auto members = Members();
    const auto script = std::find_if(members.begin(), members.end(), [](const auto& member) { return member.name == "war3map.j"; });
    Require(script != members.end(), "fixture has a main script");
    script->data.assign(70u * 1024u * 1024u, std::byte{'/'});
    members.push_back({"large-custom-code.bin", script->data}); // 自定义代码另存一份，和主脚本差不多大
    RequireSuccess(WriteVerifiedArchive(path, members), "write large script fixture");
    auto opened = MapArchiveSession::Open(path);
    RequireSuccess(opened, "open map with a large script");
    const std::array names{std::string("war3map.j"), std::string("large-custom-code.bin")};
    Require(!opened.value->CaptureExactMembers(std::span(names).first(1)).Succeeded(), "default limits stay at 64 MiB");
    auto limits = ScriptMemberLimits();
    const auto captured = opened.value->CaptureExactMembers(names, limits);
    RequireSuccess(captured, "the script and the custom code can be captured together on request");
    Require(captured.value->size() == 2 && captured.value->front().bytes.size() == 70u * 1024u * 1024u
        && captured.value->back().bytes == captured.value->front().bytes, "captured members are complete");
    ++limits.memberBytes;
    Require(!opened.value->CaptureExactMembers(names, limits).Succeeded(), "no member may be larger than one script");
    limits = ScriptMemberLimits(); ++limits.totalBytes;
    Require(!opened.value->CaptureExactMembers(names, limits).Succeeded(), "nor may several members together exceed the total");
}

void TestTerrainReadSourceIsScopedAndCannotSave() {
    TempDirectory directory;
    const auto path = directory.Path() / "terrain-source.w3x";
    auto members = Members();
    members.push_back({"war3map.w3e", Bytes("synthetic terrain wire")});
    members.push_back({"UI/MiscData.txt", Bytes("[Terrain]\nMaxSlope=90\n")});
    RequireSuccess(WriteVerifiedArchive(path, members), "write terrain source fixture");
    auto original = MapArchiveSession::Open(path);
    RequireSuccess(original, "open full source snapshot");
    auto owner = std::make_shared<const MapArchiveSession>(std::move(*original.value));
    auto view = owner->FreezeTerrainReadSource(owner);
    RequireSuccess(view, "freeze one terrain read source");
    Require(view.value->Members().empty() && view.value->HasSourceCaptureLease()
        && view.value->SourceSha256() == owner->SourceSha256(), "read source owns identity and lease without body snapshots");
    Require(view.value->TerrainReadSourceBudgetBytes() > 8192 && view.value->TerrainReadSourceBudgetBytes() < 65536
        && owner->TerrainReadSourceBudgetBytes() == 0, "new source lease has an explicit bounded ownership charge");
    const std::array names{std::string("war3map.w3e"), std::string("UI/MiscData.txt"), std::string("war3map.wpm")};
    const auto captured = view.value->CaptureExactMembers(names);
    RequireSuccess(captured, "read only explicit terrain inputs");
    Require(captured.value->at(0).bytes == Bytes("synthetic terrain wire")
        && captured.value->at(1).bytes == Bytes("[Terrain]\nMaxSlope=90\n")
        && !captured.value->at(2).present, "actual presence, absence and byte identities remain distinct");
    Require(!view.value->ReadMember("war3map.j").Succeeded()
        && !view.value->CaptureExactMembers(std::array{std::string("war3map.j")}).Succeeded(),
        "terrain read view cannot read authored script inputs");
    Require(!view.value->SaveCandidate(directory.Path() / "forbidden.w3x", {}).Succeeded()
        && !std::filesystem::exists(directory.Path() / "forbidden.w3x"), "read view does not grant map writing");
    const auto replacement = directory.Path() / "replaced.w3x";
    members.back().data = Bytes("[Terrain]\nMaxSlope=75\n");
    RequireSuccess(WriteVerifiedArchive(replacement, members), "write replacement source fixture");
    view.value->ReleaseSourceCaptureLease();
    const bool replaced = ReplaceFileW(path.c_str(), replacement.c_str(), nullptr,
        REPLACEFILE_WRITE_THROUGH | REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr) != 0;
    const auto error = replaced ? ERROR_SUCCESS : GetLastError();
    Require(replaced, "replace after the bounded read operation, Win32=" + std::to_string(error));
    Require(!view.value->CaptureExactMembers(names).Succeeded(), "replaced source cannot reuse old lease proof");
}

void TestCompleteRoundTripAndIndependentBaseline() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto originalHash = Sha256File(source);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open session");
    auto& session = *opened.value;
    Require(session.Members().size() == 5, "snapshot excludes generated listfile");
    Require(session.HasMember("UNKNOWN\\OPAQUE.BIN"), "canonical lookup");
    Require(session.HasMember("(listfile)"), "raw listfile available for reading");
    Require(!session.ReadMember("missing.bin").Succeeded(), "missing must remain missing");
    const std::vector<MemberReplacement> edits{{"WAR3MAP.WTG", Bytes("edited-wtg")},
        {"war3map.wct", Bytes("edited-wct")}, {"war3map.w3t", Bytes("new-object-member")}};
    const auto candidatePath = directory.Path() / "candidate.w3x";
    const auto saved = session.SaveCandidate(candidatePath, edits);
    RequireSuccess(saved, "save candidate");
    Require(saved.value->memberCount == 6, "new member included in receipt");
    Require(saved.value->sha256 == *Sha256File(candidatePath).value, "receipt hash verifies candidate");
    Require(session.SourceSha256() == *originalHash.value, "successful save does not silently commit original baseline");
    Require(session.ReadMember("war3map.wtg").value == std::optional(Bytes("original-wtg")), "session remains original snapshot");
    Require(session.VerifySourceUnchanged().Succeeded(), "source unchanged after save");
    auto reopened = MapArchiveSession::Open(candidatePath);
    RequireSuccess(reopened, "reopen candidate");
    Require(std::equal(reopened.value->Prefix().begin(), reopened.value->Prefix().end(), Prefix().begin()), "1024-byte prefix preserved");
    Require(reopened.value->ReadMember("war3map.wtg").value == std::optional(Bytes("edited-wtg")), "WTG replaced");
    Require(reopened.value->ReadMember("war3map.wct").value == std::optional(Bytes("edited-wct")), "WCT replaced");
    for (const auto& member : Members()) {
        if (member.name == "war3map.wtg" || member.name == "war3map.wct") continue;
        Require(reopened.value->ReadMember(member.name).value == std::optional(member.data), "untouched member bytes preserved");
    }
    Require(reopened.value->ReadMember("war3map.w3t").value == std::optional(Bytes("new-object-member")), "new member persists");
    RequireNoTemporary(directory.Path());
}

void TestReadProofOutlivesItsRequestingThread() {
    TempDirectory directory;
    const auto path = directory.Path() / "terrain-source.w3x";
    const auto body = Bytes("synthetic terrain wire");
    const std::array members{MapArchiveMember{"war3map.w3e", body}};
    RequireSuccess(WriteVerifiedArchive(path, members), "write worker source");
    auto original = MapArchiveSession::Open(path);
    RequireSuccess(original, "open worker source");
    auto owner = std::make_shared<const MapArchiveSession>(std::move(*original.value));
    Result<MapArchiveSession> view;
    std::thread worker([&] { view = owner->FreezeTerrainReadSource(owner); });
    worker.join();
    RequireSuccess(view, "read source survives worker completion");
    const bool granted = std::ranges::any_of(view.diagnostics, [](const auto& item) {
        return item.code == "TERRAIN_READ_SOURCE_PROOF_STATUS" && item.message.find("reusable=1") != std::string::npos;
    });
    std::atomic<unsigned> reused{0}, full{0};
    DiagnosticTrace::Configure([&](std::string_view event) {
        if (event == "core-map-exact-proof-reused") ++reused;
        if (event == "core-map-exact-proof-full-read") ++full;
    });
    struct ResetTrace { ~ResetTrace() { DiagnosticTrace::Configure({}); } } reset;
    const auto captured = view.value->CaptureExactMembers(std::array{std::string("war3map.w3e")});
    RequireSuccess(captured, "capture on a different thread");
    Require(captured.value->at(0).bytes == body, "worker handoff preserves exact member verification");
    Require(granted ? reused == 1 && full == 0 : full == 1,
        "granted read proof must remain reusable after the requesting thread exits; unsupported leases rehash");
}

void TestRejectedChangesLeaveSessionAndFilesUntouched() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open rejection fixture");
    auto& session = *opened.value;
    const auto sourceHash = session.SourceSha256();
    const std::vector<std::vector<MemberReplacement>> rejected{
        {{"war3map.wtg", Bytes("single-half")}},
        {{"War3Map.w3u", Bytes("first")}, {"WAR3MAP.W3U", Bytes("second")}},
        {{"a/b.txt", Bytes("first")}, {"a\\b.txt", Bytes("second")}},
        {{"../escape.bin", Bytes("invalid")}},
        {{"folder//empty.bin", Bytes("invalid")}},
        {{"C:/absolute.bin", Bytes("invalid")}},
        {{"folder/NUL.bin", Bytes("invalid")}},
        {{"(LISTFILE)", Bytes("replacement")}}
    };
    for (std::size_t i = 0; i < rejected.size(); ++i) {
        const auto target = directory.Path() / ("rejected-" + std::to_string(i) + ".w3x");
        Require(!session.SaveCandidate(target, rejected[i]).Succeeded(), "invalid replacement must fail");
        Require(!std::filesystem::exists(target), "invalid replacement must not publish candidate");
    }
    Require(!session.SaveCandidate(source, {}).Succeeded(), "cannot overwrite source");
    const auto occupied = directory.Path() / "occupied.w3x";
    { std::ofstream file(occupied, std::ios::binary); file << "keep-me"; }
    const auto occupiedHash = Sha256File(occupied);
    Require(!session.SaveCandidate(occupied, {}).Succeeded(), "cannot overwrite other existing target");
    Require(Sha256File(occupied).value == occupiedHash.value, "existing target remains untouched");
    Require(!session.SaveCandidate(directory.Path() / "missing" / "candidate.w3x", {}).Succeeded(), "missing parent is rejected");
    Require(session.SourceSha256() == sourceHash && Sha256File(source).value == std::optional(sourceHash), "failure does not change baseline");
    RequireNoTemporary(directory.Path());
}

void TestExternalSourceChangeAndReplacement() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open external-change fixture");
    {
        std::fstream file(source, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(20); file.put('x');
    }
    Require(!opened.value->VerifySourceUnchanged().Succeeded(), "in-place mutation detected");
    const auto staleCapture = opened.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"});
    Require(!staleCapture.Succeeded() && !staleCapture.value && staleCapture.diagnostics.front().code == "SOURCE_CHANGED",
        "exact capture rejects a stale source without returning partial bytes");
    const auto staleIdentity = opened.value->DescribeExactMemberIdentities(opened.value->SourceSha256(), std::vector<std::string>{"war3map.j"});
    Require(!staleIdentity.value && staleIdentity.diagnostics.front().code == "SOURCE_CHANGED",
        "member identities cannot convert an actual stale-source read failure into absence");
    const auto target = directory.Path() / "changed-source.w3x";
    Require(!opened.value->SaveCandidate(target, {}).Succeeded() && !std::filesystem::exists(target), "changed source blocks publication");
    Require(opened.value->ReadMember("war3map.wtg").value == std::optional(Bytes("original-wtg")), "external changes never enter snapshot");

    const auto independent = directory.Path() / "identity.w3x";
    RequireSuccess(WriteVerifiedArchive(independent, Members()), "write identity fixture");
    auto identitySession = MapArchiveSession::Open(independent);
    RequireSuccess(identitySession, "open identity fixture");
    const auto moved = directory.Path() / "original-file-object.w3x";
    std::filesystem::rename(independent, moved);
    std::filesystem::copy_file(moved, independent);
    Require(Sha256File(independent).value == std::optional(identitySession.value->SourceSha256()), "replacement has equal bytes");
    Require(!identitySession.value->VerifySourceUnchanged().Succeeded(), "equal-byte replacement must still invalidate identity");
    Require(!identitySession.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"}).value,
        "equal-byte replacement also invalidates exact capture");
}

void PutU32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::filesystem::path CreateOpaqueSource(const TempDirectory& directory, bool aliasHash = false,
    const std::string& opaqueName = "opaque.bin", const std::string& listed = "known.bin\r\n") {
    const auto& crypt = Mpq::MpqCrypt::Instance();
    const auto known = Bytes("old-known");
    const auto opaque = Bytes("secret-raw-12345");
    const auto listfile = Bytes(listed);
    constexpr std::uint32_t hashCount = 8;
    constexpr std::uint32_t blockCount = 3;
    const std::uint32_t knownPos = 32;
    const std::uint32_t opaquePos = knownPos + static_cast<std::uint32_t>(known.size());
    const std::uint32_t listPos = opaquePos + static_cast<std::uint32_t>(opaque.size());
    const std::uint32_t hashPos = listPos + static_cast<std::uint32_t>(listfile.size());
    const std::uint32_t blockPos = hashPos + hashCount * 16;
    const std::uint32_t archiveSize = blockPos + blockCount * 16;
    std::vector<std::byte> bytes(archiveSize);
    PutU32(bytes, 0, 0x1A51504D); PutU32(bytes, 4, 32); PutU32(bytes, 8, archiveSize);
    PutU32(bytes, 12, 0x00030000); PutU32(bytes, 16, hashPos); PutU32(bytes, 20, blockPos);
    PutU32(bytes, 24, hashCount); PutU32(bytes, 28, blockCount);
    std::copy(known.begin(), known.end(), bytes.begin() + knownPos);
    std::copy(opaque.begin(), opaque.end(), bytes.begin() + opaquePos);
    crypt.EncryptBlock(bytes.data() + opaquePos, opaque.size(),
        crypt.HashString(std::string_view(opaqueName).substr(opaqueName.find_last_of('\\') + 1), Mpq::MpqCrypt::HashType::FileKey));
    std::copy(listfile.begin(), listfile.end(), bytes.begin() + listPos);
    std::fill(bytes.begin() + hashPos, bytes.begin() + blockPos, std::byte{0xFF});
    const auto putHash = [&](std::string_view name, std::uint32_t blockIndex) {
        std::uint32_t bucket = crypt.HashString(name, Mpq::MpqCrypt::HashType::TableOffset) & (hashCount - 1);
        while (true) {
            const auto at = hashPos + bucket * 16;
            std::uint32_t current = 0;
            std::memcpy(&current, bytes.data() + at + 12, 4);
            if (current == 0xFFFFFFFF) {
                PutU32(bytes, at, crypt.HashString(name, Mpq::MpqCrypt::HashType::NameA));
                PutU32(bytes, at + 4, crypt.HashString(name, Mpq::MpqCrypt::HashType::NameB));
                PutU32(bytes, at + 8, 0); PutU32(bytes, at + 12, blockIndex);
                return;
            }
            bucket = (bucket + 1) & (hashCount - 1);
        }
    };
    putHash("known.bin", 0);
    putHash(opaqueName, aliasHash ? 0 : 1);
    putHash("(listfile)", 2);
    crypt.EncryptBlock(bytes.data() + hashPos, hashCount * 16,
        crypt.HashString("(hash table)", Mpq::MpqCrypt::HashType::FileKey));
    PutU32(bytes, blockPos, knownPos); PutU32(bytes, blockPos + 4, static_cast<std::uint32_t>(known.size()));
    PutU32(bytes, blockPos + 8, static_cast<std::uint32_t>(known.size()));
    PutU32(bytes, blockPos + 12, Mpq::kFileExists | Mpq::kFileSingleUnit);
    PutU32(bytes, blockPos + 16, opaquePos); PutU32(bytes, blockPos + 20, static_cast<std::uint32_t>(opaque.size()));
    PutU32(bytes, blockPos + 24, static_cast<std::uint32_t>(opaque.size()));
    PutU32(bytes, blockPos + 28, Mpq::kFileExists | Mpq::kFileSingleUnit | Mpq::kFileEncrypted);
    PutU32(bytes, blockPos + 32, listPos); PutU32(bytes, blockPos + 36, static_cast<std::uint32_t>(listfile.size()));
    PutU32(bytes, blockPos + 40, static_cast<std::uint32_t>(listfile.size()));
    PutU32(bytes, blockPos + 44, Mpq::kFileExists | Mpq::kFileSingleUnit);
    crypt.EncryptBlock(bytes.data() + blockPos, blockCount * 16,
        crypt.HashString("(block table)", Mpq::MpqCrypt::HashType::FileKey));
    const auto path = directory.Path() / (aliasHash ? "opaque-alias.w3x" : "opaque-source.w3x");
    { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    return path;
}

// 一个文件在归档里的原始字节。
std::vector<std::byte> RawBytes(const std::filesystem::path& path, const std::string& name) {
    auto archive = Mpq::MpqArchive::OpenReadOnly(path);
    RequireSuccess(archive, "open the archive");
    const auto found = archive.value->QueryKnownFilesReadOnly(std::vector<std::string>{name});
    Require(found.Succeeded() && found.value->size() == 1, "find " + name);
    const auto block = archive.value->BlockTableEntries()[found.value->front().blockIndex];
    const auto bytes = ReadBytes(path);
    const auto begin = bytes.begin() + static_cast<std::ptrdiff_t>(archive.value->ArchivePrefixSize()) + block.filePos;
    return {begin, begin + block.compressedSize};
}

void TestNamelessFilesSurviveASave() {
    TempDirectory directory;
    const auto source = CreateOpaqueSource(directory);
    auto originalArchive = Mpq::MpqArchive::OpenReadOnly(source);
    RequireSuccess(originalArchive, "open opaque fixture");
    Require(!originalArchive.value->ListFilesStrict().Succeeded(), "full rewrite must reject anonymous block");
    Require(originalArchive.value->ReadFile("opaque.bin").value == std::optional(Bytes("secret-raw-12345")),
        "opaque encrypted member has stable fixture identity");
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open opaque-preserving session");
    Require(session.value->HasOpaqueMembers(), "session exposes incomplete inventory");
    Require(session.value->OpaqueMemberCount() == 1, "session counts anonymous members");
    Require(session.value->Members().size() == 1, "only listed named member is available to editor");
    const auto target = directory.Path() / "opaque-candidate.w3x";
    const std::vector<MemberReplacement> edits{{"KNOWN.BIN", Bytes("new-known-longer")}};
    const auto saved = session.value->SaveCandidate(target, edits);
    RequireSuccess(saved, "save a map with a nameless file");
    Require(saved.value->memberCount == 2, "receipt counts named and anonymous members");
    auto candidate = Mpq::MpqArchive::OpenReadOnly(target);
    RequireSuccess(candidate, "reopen opaque candidate");
    Require(candidate.value->ReadFile("known.bin").value == std::optional(Bytes("new-known-longer")),
        "named replacement is readable");
    Require(candidate.value->ReadFile("opaque.bin").value == std::optional(Bytes("secret-raw-12345")),
        "anonymous encrypted file remains readable with original name");
    Require(RawBytes(target, "opaque.bin") == RawBytes(source, "opaque.bin"), "not a byte of it changed");
    auto reopened = MapArchiveSession::Open(target);
    RequireSuccess(reopened, "candidate remains editable with opaque-preserving mode");
    Require(reopened.value->HasOpaqueMembers(), "anonymous member still intentionally anonymous");
    auto rebased = session.value->AfterSave(*saved.value, edits);
    RequireSuccess(rebased, "opaque save rebases after actual-file verification");
    Require(rebased.value->HasOpaqueMembers() && rebased.value->SourceSha256() == reopened.value->SourceSha256(),
        "opaque rebase keeps the verified file baseline");
    auto forgedReceipt = *saved.value;
    forgedReceipt.sha256[0] = forgedReceipt.sha256[0] == '0' ? '1' : '0';
    const auto forged = session.value->AfterSave(forgedReceipt, edits);
    Require(!forged.Succeeded() && !forged.value && forged.diagnostics.front().code == "SAVED_FILE_CHANGED",
        "opaque path refuses a forged receipt digest");
    // 图里有、清单没写的，不能换也不能删。
    const auto rejected = directory.Path() / "refused.w3x";
    const std::vector<MemberReplacement> unlisted{{"opaque.bin", Bytes("forbidden")}};
    const auto refusedEdit = session.value->SaveCandidate(rejected, unlisted);
    Require(!refusedEdit.Succeeded() && refusedEdit.diagnostics.front().message.find("清单没有写 opaque.bin，改了存不回去") != std::string::npos,
        "a file that is there but not listed is not taken for a new one");
    const auto refusedRemoval = session.value->SaveCandidate(rejected, {}, std::vector<std::string>{"opaque.bin"});
    Require(!refusedRemoval.Succeeded() && refusedRemoval.diagnostics.front().message.find("清单没有写 opaque.bin，删不掉") != std::string::npos,
        "nor can it be deleted");
    Require(!std::filesystem::exists(rejected), "a refused save leaves no candidate");
    Require(!MapArchiveSession::Open(CreateOpaqueSource(directory, true)).Succeeded(),
        "aliased hash-to-block identity rejects opaque session");
    RequireNoTemporary(directory.Path());
}

// 有文件认不出名字的图存很多次：换掉的文件照常压缩，从第一个空出来的地方起重写，不会越存越大。
void TestRepeatedOpaqueSavesDoNotGrow() {
    TempDirectory directory;
    constexpr auto encrypted = Mpq::kFileExists | Mpq::kFileSingleUnit | Mpq::kFileEncrypted;
    const auto text = [](char letter) { return std::vector<std::byte>(30000, static_cast<std::byte>(letter)); }; // 压得很小
    const auto secret = Bytes("secret-raw-12345"), odd = Bytes("nobody-knows-what-this-is");
    // 存一次，返回新文件；内容、清单和认不出名字的文件都核对一遍。
    int saves = 0;
    const auto save = [&](const std::filesystem::path& from, const std::vector<MemberReplacement>& edits) {
        auto session = MapArchiveSession::Open(from);
        RequireSuccess(session, "open the map");
        Require(session.value->OpaqueMemberCount() == 1, "one file has no name");
        const auto to = directory.Path() / ("saved-" + std::to_string(++saves) + ".w3x");
        RequireSuccess(session.value->SaveCandidate(to, edits), "save the map");
        auto before = Mpq::MpqArchive::OpenReadOnly(from), after = Mpq::MpqArchive::OpenReadOnly(to);
        RequireSuccess(before, "open the source"); RequireSuccess(after, "open the saved map");
        Require(after.value->ReadFile("hidden.bin").value == std::optional(secret), "the file without a name is still there");
        for (const auto& member : session.value->Members()) {
            const auto edit = std::ranges::find(edits, member.name, &MemberReplacement::name);
            Require(after.value->ReadFile(member.name).value == std::optional(edit == edits.end() ? member.data : edit->data), "every file reads back");
            Require(edit != edits.end() || RawBytes(to, member.name) == RawBytes(from, member.name), "what was not edited is copied as it is");
        }
        Require(RawBytes(to, "hidden.bin") == RawBytes(from, "hidden.bin"), "so is the one without a name");
        return to;
    };
    const auto place = [](const std::filesystem::path& path, std::string_view name) {
        auto archive = Mpq::MpqArchive::OpenReadOnly(path);
        const std::vector<std::string> names{std::string(name)};
        const auto found = archive.value->QueryKnownFilesReadOnly(names);
        Require(found.Succeeded() && found.value->size() == 1, "find the file");
        return archive.value->BlockTableEntries()[found.value->front().blockIndex].filePos;
    };
    const auto startsWith = [](const std::filesystem::path& path, std::vector<std::byte> expected) {
        auto bytes = ReadBytes(path);
        for (auto* one : {&bytes, &expected}) for (const std::size_t at : {8, 0x10, 0x14}) PutU32(*one, at, 0); // 归档大小和两张表的位置会变
        return bytes.size() >= expected.size() && std::equal(expected.begin(), expected.end(), bytes.begin());
    };

    // 平常的排法：文件、哈希表、块表。两个文件轮流改，空出来的地方由后面的补上，第二次以后大小就不再变。
    auto path = PlaceArchive(directory.Path() / "source.w3x", {{"a.txt", text('a')}, {"hidden.bin", secret, encrypted}, {"b.txt", text('b')},
        {"(listfile)", Bytes("a.txt\r\nb.txt\r\n")}, {"#hash"}, {"#blocks"}});
    const auto original = ReadBytes(path);
    Require(startsWith(save(path, {{"b.txt", text('z')}}), {original.begin(), original.begin() + place(path, "b.txt")}),
        "everything before the replaced file stays as it was");
    std::size_t size = 0;
    for (int round = 0; round < 6; ++round) {
        path = save(path, {{round % 2 ? "b.txt" : "a.txt", text(static_cast<char>('c' + round))}});
        const auto now = ReadBytes(path).size();
        Require(now < original.size() - (round ? 55000 : 25000), "the old contents are gone and the new ones are compressed"); // 原来一个就是三万
        Require(round < 2 || now <= size + 16, "saving again does not make the map larger");
        size = now;
    }
    Require(place(path, "hidden.bin") == 32, "the file without a name moved up as well");
    Require(ReadBytes(save(path, {{"a.txt", text('x')}, {"b.txt", text('y')}})).size() <= size + 16, "both at once");

    // 末尾夹着来历不明的内容：留在原处，从它后面写；再存一次也不会接着变大。
    const auto withOdd = PlaceArchive(directory.Path() / "odd.w3x", {{"a.txt", text('a')}, {"hidden.bin", secret, encrypted},
        {"(listfile)", Bytes("a.txt\r\n")}, {"#hash"}, {"#odd", odd}, {"#blocks"}});
    const auto oddBytes = ReadBytes(withOdd);
    const std::vector<std::byte> untilOdd(oddBytes.begin(), oddBytes.end() - 3 * 16);
    const auto oddOnce = save(withOdd, {{"a.txt", text('c')}}), oddTwice = save(oddOnce, {{"a.txt", text('d')}});
    Require(startsWith(oddOnce, untilOdd) && startsWith(oddTwice, untilOdd), "unknown bytes stay where they are");
    Require(ReadBytes(oddTwice).size() <= ReadBytes(oddOnce).size() + 16, "and the map does not grow");

    // 密钥跟着位置走的文件不挪，也不盖掉；排在它后面、不用动的也留在原处。
    const auto last = PlaceArchive(directory.Path() / "last.w3x", {{"a.txt", text('a')}, {"(listfile)", Bytes("a.txt\r\nb.txt\r\nc.txt\r\n")},
        {"#hash"}, {"#blocks"}, {"c.txt", text('c')}, {"b.txt", Bytes("key-by-position!"), encrypted | Mpq::kFileFixKey}, {"hidden.bin", secret, encrypted}});
    const auto lastOnce = save(last, {{"a.txt", text('d')}}), lastTwice = save(lastOnce, {{"a.txt", text('e')}});
    for (const auto* name : {"b.txt", "c.txt", "hidden.bin"})
        Require(place(last, name) == place(lastOnce, name) && place(last, name) == place(lastTwice, name), "nothing before them moves");
    Require(ReadBytes(lastTwice).size() <= ReadBytes(lastOnce).size() + 16, "only what comes after them is written again");
    const auto keyed = PlaceArchive(directory.Path() / "keyed.w3x", {{"a.txt", text('a')}, {"hidden.bin", secret, encrypted},
        {"(listfile)", Bytes("a.txt\r\nb.txt\r\nc.txt\r\n")}, {"#hash"}, {"b.txt", Bytes("key-by-position!"), encrypted | Mpq::kFileFixKey},
        {"c.txt", text('c')}, {"#blocks"}});
    const auto keyedOnce = save(keyed, {{"a.txt", text('d')}});
    Require(place(keyed, "b.txt") == place(keyedOnce, "b.txt") && place(keyed, "c.txt") == place(keyedOnce, "c.txt"), "the ones that may move start right after it");
    const auto keyedTwice = save(keyedOnce, {{"c.txt", text('e')}});
    Require(place(keyed, "b.txt") == place(keyedTwice, "b.txt") && ReadBytes(keyedTwice).size() < ReadBytes(keyed).size() - 25000,
        "its key belongs to its place; the space of the replaced one is used again");
    // 换掉的正好排在它前面：空出来的地方就空着，不能把它往前拉。
    const auto behind = PlaceArchive(directory.Path() / "behind.w3x", {{"a.txt", text('a')}, {"hidden.bin", secret, encrypted},
        {"(listfile)", Bytes("a.txt\r\nb.txt\r\nc.txt\r\n")}, {"#hash"}, {"c.txt", text('c')},
        {"b.txt", Bytes("key-by-position!"), encrypted | Mpq::kFileFixKey}, {"#blocks"}});
    const auto behindOnce = save(behind, {{"c.txt", text('d')}}), behindTwice = save(behindOnce, {{"c.txt", text('e')}});
    Require(place(behind, "b.txt") == place(behindOnce, "b.txt") && place(behind, "b.txt") == place(behindTwice, "b.txt"),
        "a freed place in front does not pull it along");
    Require(ReadBytes(behindTwice).size() <= ReadBytes(behindOnce).size() + 16, "and the map does not grow either");
    // 空文件不占地方，可是它写着的位置不能落到变小了的归档外面。
    save(PlaceArchive(directory.Path() / "empty.w3x", {{"a.txt", text('a')}, {"hidden.bin", secret, encrypted},
        {"(listfile)", Bytes("a.txt\r\nempty.txt\r\n")}, {"#hash"}, {"#blocks"}, {"empty.txt", {}}}), {{"a.txt", text('b')}});
    RequireNoTemporary(directory.Path());
}

// 有文件认不出名字的图也能新加、删除和改名：名字、清单和内容都对，认不出名字的还找得到，删掉的地方收回来。
void TestFilesComeAndGoBesideNamelessOnes() {
    TempDirectory directory;
    const auto bucket = [](std::string_view name) { return Mpq::MpqCrypt::Instance().HashString(name, Mpq::MpqCrypt::HashType::TableOffset) & 15; };
    std::vector<std::string> crowd; // 都从 hidden.bin 那一格开始找：排在前面的删掉以后，后面的还要找得到
    for (int i = 0; crowd.size() < 3; ++i)
        if (auto name = "file" + std::to_string(i) + ".txt"; bucket(name) == bucket("hidden.bin")) crowd.push_back(std::move(name));
    const std::vector<std::byte> big(30000, std::byte{'x'});
    const std::string kept = crowd[1] + "\r\ngone long ago.txt\r\nbad?.txt\r\n"; // 清单里原来的行，指不到文件的也留着
    const auto source = PlaceArchive(directory.Path() / "source.w3x", {{crowd[0], big}, {crowd[1], Bytes("second")},
        {"hidden.bin", Bytes("secret-raw-12345"), Mpq::kFileExists | Mpq::kFileSingleUnit | Mpq::kFileEncrypted},
        {"(listfile)", Bytes(crowd[0] + "\r\n\r\n" + kept)}, {"#hash"}, {"#blocks"}});
    const auto blocks = [](const std::filesystem::path& path) {
        auto archive = Mpq::MpqArchive::OpenReadOnly(path);
        RequireSuccess(archive, "count the entries");
        return archive.value->BlockTableEntries().size();
    };
    // 存一次；expected 是存完以后认得出名字的全部文件。
    int saves = 0;
    const auto save = [&](const std::filesystem::path& from, const std::vector<MemberReplacement>& edits, const std::vector<std::string>& removals,
                          const std::vector<MemberReplacement>& expected, const std::string& listed) {
        auto session = MapArchiveSession::Open(from);
        RequireSuccess(session, "open the map");
        const auto to = directory.Path() / ("saved-" + std::to_string(++saves) + ".w3x");
        const auto written = session.value->SaveCandidate(to, edits, removals);
        RequireSuccess(written, "save the map");
        Require(written.value->memberCount == expected.size() + 1, "the receipt counts what is in the file");
        auto after = session.value->AfterSave(*written.value, edits, removals);
        RequireSuccess(after, "go on with the saved file");
        Require(after.value->OpaqueMemberCount() == 1 && after.value->Members().size() == expected.size(), "one file has no name, the others are known");
        for (const auto& file : expected)
            Require(after.value->ReadMember(file.name).value == std::optional(file.data), "the content of " + file.name);
        for (const auto& name : removals)
            Require(!after.value->HasMember(name) && after.value->OpenedDirectoryLacks(name), name + " is gone");
        auto archive = Mpq::MpqArchive::OpenReadOnly(to);
        RequireSuccess(archive, "open the saved map");
        Require(archive.value->ReadFile("(listfile)").value == std::optional(Bytes(listed)), "the list names what is there");
        Require(archive.value->ReadFile("hidden.bin").value == std::optional(Bytes("secret-raw-12345"))
            && RawBytes(to, "hidden.bin") == RawBytes(source, "hidden.bin"), "the file without a name is found by its name as before");
        return to;
    };
    const auto removed = save(source, {}, {crowd[0]}, {{crowd[1], Bytes("second")}}, kept);
    Require(ReadBytes(removed).size() < ReadBytes(source).size() - 29000 && blocks(removed) == blocks(source), "its place is used again");
    save(source, {{"图标/新的.txt", Bytes("added")}, {"folder\\" + crowd[0], big}, {crowd[1], Bytes("changed")}}, {crowd[0]},
        {{crowd[1], Bytes("changed")}, {"图标\\新的.txt", Bytes("added")}, {"folder\\" + crowd[0], big}},
        kept + "图标\\新的.txt\r\nfolder\\" + crowd[0] + "\r\n");
    // 加了删、删了加：空出来的条目接着用，什么也不留下。
    auto path = removed;
    for (int round = 0; round < 3; ++round) {
        path = save(path, {{crowd[2], big}}, {}, {{crowd[1], Bytes("second")}, {crowd[2], big}}, kept + crowd[2] + "\r\n");
        Require(blocks(path) == blocks(source), "the empty entry is used");
        path = save(path, {}, {crowd[2]}, {{crowd[1], Bytes("second")}}, kept);
    }
    Require(ReadBytes(path).size() <= ReadBytes(removed).size() + 16, "coming and going leaves nothing behind");
    // 文件表不能变大：正好装满可以，再多一个就说明原因。
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open the map once more");
    Require(session.value->RoomForNewMembers() == 12, "16 places, 4 of them taken");
    std::vector<MemberReplacement> many;
    for (int i = 0; i < 12; ++i) many.push_back({"new" + std::to_string(i) + ".txt", Bytes("new")});
    std::vector<MemberReplacement> all{{crowd[0], big}, {crowd[1], Bytes("second")}};
    all.insert(all.end(), many.begin(), many.end());
    std::string listed = crowd[0] + "\r\n" + kept;
    for (const auto& file : many) listed += file.name + "\r\n";
    const auto full = save(source, many, {}, all, listed);
    Require(blocks(full) == blocks(source) + 12, "every file has its entry");
    many.push_back({"one too many.txt", Bytes("new")});
    const auto target = directory.Path() / "refused.w3x";
    const auto refused = session.value->SaveCandidate(target, many);
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "OPAQUE_HASH_TABLE_FULL"
        && refused.diagnostics.front().message.find("加不进 one too many.txt") != std::string::npos && !std::filesystem::exists(target), "the table cannot grow");
    RequireNoTemporary(directory.Path());
}

// 图里记着每个文件的 CRC，游戏读完一个文件就比：换掉的文件和以前换过没有跟着改的，记录清成 0，别的照旧。
void TestStaleChecksumsAreCleared() {
    const auto crc = [](const std::vector<std::byte>& data) { // 一位一位地算，不用产品里的那一份
        std::uint32_t value = 0xFFFFFFFF;
        for (const auto byte : data) {
            value ^= std::to_integer<std::uint32_t>(byte);
            for (int bit = 0; bit < 8; ++bit) value = value >> 1 ^ (value & 1 ? 0xEDB88320u : 0u);
        }
        return ~value;
    };
    const auto first = Bytes("first"), hidden = Bytes("hidden"), second = Bytes("second"), third = Bytes("third"), listed = Bytes("a.txt\r\nb.txt\r\nc.txt\r\n");
    // 每个块一格，先后就是下面摆放的先后；时间和 MD5 随便填一个数，只看有没有被动过。
    const auto records = [&](std::uint32_t kinds, bool saved) {
        const std::array<std::uint32_t, 6> sums{saved ? 0 : crc(first), 0x11111111, crc(second), saved ? 0 : crc(third) ^ 1, crc(listed), 0};
        std::vector<std::byte> bytes(8 + (kinds & 1 ? 24 : 0));
        PutU32(bytes, 0, 100); PutU32(bytes, 4, kinds);
        if (kinds & 1) for (std::size_t i = 0; i < sums.size(); ++i) PutU32(bytes, 8 + i * 4, sums[i]);
        if (kinds & 2) bytes.insert(bytes.end(), 48, std::byte{0x5A});
        if (kinds & 4) for (std::size_t i = 0; i < 6; ++i)
            bytes.insert(bytes.end(), 16, saved && (i == 0 || (i == 3 && kinds & 1)) ? std::byte{0} : std::byte{0x33});
        return bytes;
    };
    const auto save = [&](const std::vector<std::byte>& attributes, const std::vector<MemberReplacement>& added = {}, const std::vector<std::string>& removals = {}) {
        TempDirectory directory;
        const auto source = PlaceArchive(directory.Path() / "source.w3x", {{"a.txt", first}, {"hidden.bin", hidden}, {"b.txt", second}, {"c.txt", third},
            {"(listfile)", listed}, {"(attributes)", attributes}, {"#hash"}, {"#blocks"}});
        auto session = MapArchiveSession::Open(source);
        RequireSuccess(session, "open a map with checksums and a nameless file");
        Require(session.value->OpaqueMemberCount() == 1, "one file has no name");
        const auto target = directory.Path() / "saved.w3x";
        std::vector<MemberReplacement> edits{{"a.txt", Bytes("another first")}};
        edits.insert(edits.end(), added.begin(), added.end());
        RequireSuccess(session.value->SaveCandidate(target, edits, removals), "save the map");
        auto saved = Mpq::MpqArchive::OpenReadOnly(target);
        RequireSuccess(saved, "open the saved map");
        Require(saved.value->ReadFile("a.txt").value == std::optional(Bytes("another first")) && saved.value->ReadFile("c.txt").value == std::optional(third),
            "the files are right");
        return *saved.value->ReadFile("(attributes)").value;
    };
    for (const std::uint32_t kinds : {1u, 3u, 4u, 7u})
        Require(save(records(kinds, false)) == records(kinds, true), "only the records that no longer fit are cleared, kinds " + std::to_string(kinds));
    // 删掉的和新加的用同一格，那一格要清掉；清单重写了，它的记录也不能留。
    auto expected = records(1, true);
    PutU32(expected, 8 + 2 * 4, 0); PutU32(expected, 8 + 4 * 4, 0);
    Require(save(records(1, false), {}, {"b.txt"}) == expected, "the record of a deleted file is cleared");
    Require(save(records(1, false), {{"d.txt", Bytes("fourth")}}, {"b.txt"}) == expected, "a new file does not inherit it");
    PutU32(expected, 8 + 2 * 4, crc(second));
    Require(save(records(1, false), {{"d.txt", Bytes("fourth")}}) == expected, "with one more file the table is too short, which the game does not read either");
    auto odd = records(3, false);
    odd.push_back(std::byte{0});
    Require(save(odd) == odd, "a table of the wrong size, which the game does not read, stays as it is");
}

// 中文名（UTF-8）和别的名字一样：能换、能加、能删，存好再打开还在。
void TestChineseNamesAreNames() {
    TempDirectory directory;
    const auto source = CreateOpaqueSource(directory, false, "资源\\背景.bin", "known.bin\r\n资源\\背景.bin\r\n");
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "a Chinese name is a name");
    Require(!session.value->HasOpaqueMembers() && session.value->HasMember("资源/背景.BIN")
        && session.value->ReadMember("资源\\背景.bin").value == std::optional(Bytes("secret-raw-12345")), "it is listed and read like any other");
    const auto renamed = directory.Path() / "renamed.w3x";
    const std::vector<MemberReplacement> named{{"资源\\背景.bin", Bytes("new")}, {"图标\\新的.blp", Bytes("added")}};
    const std::vector<std::string> gone{"known.bin"};
    RequireSuccess(session.value->SaveCandidate(renamed, named, gone), "replace, add and remove");
    auto after = MapArchiveSession::Open(renamed);
    RequireSuccess(after, "open the saved map");
    Require(!after.value->HasOpaqueMembers() && after.value->ReadMember("资源\\背景.bin").value == std::optional(Bytes("new"))
        && after.value->ReadMember("图标\\新的.blp").value == std::optional(Bytes("added")) && !after.value->HasMember("known.bin"),
        "the names and contents are what was saved");
}

// 原版编辑器存的中文名文件，游戏的算法找不到：按名字照样读得到，在这里存一次，名字就按游戏的算法记好了。
void TestNamesStoredByTheWorldEditor() {
    TempDirectory directory;
    constexpr auto plain = Mpq::kFileExists | Mpq::kFileSingleUnit;
    const std::string chinese = "war3mapImported\\图标.tga", gbk = "war3mapImported\\\xB1\xB3\xBE\xB0.tga", readable = "war3mapImported\\背景.tga";
    const auto notes = [](const auto& diagnostics) { return std::ranges::count_if(diagnostics, [](const Diagnostic& item) { return item.code == "LISTFILE_EDITOR_NAMES"; }); };
    // 两个数是真的原版编辑器存在图里的。
    const auto& crypt = Mpq::MpqCrypt::Instance();
    Require(crypt.EditorNameHashes(chinese) == Mpq::MpqCrypt::NamePair{0x879C177A, 0xF9722E6F} && crypt.NameHashes(chinese) != crypt.EditorNameHashes(chinese)
        && crypt.EditorNameHashes("war3map.j") == crypt.NameHashes("war3map.j"), "only names with other letters are stored differently");
    const auto listed = Bytes("known.bin\r\n" + chinese + "\r\n" + gbk + "\r\n");
    const auto source = PlaceArchive(directory.Path() / "editor.w3x", {{"known.bin", Bytes("known")}, {chinese, Bytes("icon"), plain, true},
        {gbk, Bytes("background"), plain, true}, {"(listfile)", listed}, {"#hash"}, {"#blocks"}});
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open a map the World Editor saved");
    Require(!session.value->HasOpaqueMembers() && session.value->ReadMember(chinese).value == std::optional(Bytes("icon"))
        && session.value->ReadMember(readable).value == std::optional(Bytes("background")), "both files are read by their names");
    Require(!session.value->OpenedDirectoryLacks(chinese) && !session.value->OpenedDirectoryLacks(readable), "they are not called missing");
    const std::vector<std::string> wanted{chinese, readable, "war3mapImported\\没有.tga"};
    const auto exact = session.value->CaptureExactMembers(wanted);
    RequireSuccess(exact, "ask for the names one by one");
    Require((*exact.value)[0].present && (*exact.value)[1].present && !(*exact.value)[2].present, "only the third is not there");
    auto before = Mpq::MpqArchive::OpenReadOnly(source);
    RequireSuccess(before, "open the archive");
    Require(before.value->EditorStoredNames().size() == 2 && notes(before.value->ListFilesStrict().diagnostics) == 1, "the archive says how they are stored");
    const auto target = directory.Path() / "saved.w3x";
    const std::vector<MemberReplacement> edits{{"known.bin", Bytes("changed")}};
    RequireSuccess(session.value->SaveCandidate(target, edits), "save the map");
    auto after = Mpq::MpqArchive::OpenReadOnly(target);
    RequireSuccess(after, "open the saved map");
    Require(after.value->EditorStoredNames().empty() && notes(after.value->ListFilesStrict().diagnostics) == 0
        && after.value->ReadFile(chinese).value == std::optional(Bytes("icon")) && after.value->ReadFile(readable).value == std::optional(Bytes("background")),
        "now the names are stored the way the game looks for them");
    // 图里还有认不出名字的文件：一样，存一次名字就记对了，换没换过它都行。
    const auto mixed = PlaceArchive(directory.Path() / "mixed.w3x", {{"known.bin", Bytes("known")}, {chinese, Bytes("icon"), plain, true},
        {"hidden.bin", Bytes("hidden")}, {"(listfile)", listed}, {"#hash"}, {"#blocks"}});
    auto partly = MapArchiveSession::Open(mixed);
    RequireSuccess(partly, "open a map with a nameless file as well");
    Require(partly.value->OpaqueMemberCount() == 1 && partly.value->ReadMember(chinese).value == std::optional(Bytes("icon")), "one file has no name");
    for (const MemberReplacement& edit : {MemberReplacement{chinese, Bytes("another icon")}, MemberReplacement{"known.bin", Bytes("changed")}}) {
        const auto kept = directory.Path() / (edit.name == chinese ? "icon.w3x" : "known.w3x");
        RequireSuccess(partly.value->SaveCandidate(kept, std::span(&edit, 1)), "replace a file");
        auto again = Mpq::MpqArchive::OpenReadOnly(kept);
        RequireSuccess(again, "open it again");
        Require(again.value->EditorStoredNames().empty() && notes(again.value->ListFilesPreservingOpaque().diagnostics) == 0
            && again.value->ReadFile(chinese).value == std::optional(edit.name == chinese ? edit.data : Bytes("icon"))
            && again.value->ReadFile("hidden.bin").value == std::optional(Bytes("hidden")), "the game finds the file now, and the one without a name as before");
    }
}

// 清单里不是 UTF-8 的名字、不规矩的名字当成没有名字：图照样能保存，那些文件和清单原样留着。
void TestUnusableListedNamesAreKeptAsTheyAre() {
    for (const std::string name : {"资源\\\xB1\xB3\xBE\xB0.bin", "\xB1\xB3\xBE\xB0.bin", "bad?.bin", "tail .\\x.bin", "dot..\\x.bin"}) {
        TempDirectory directory;
        const std::string listed = "known.bin\r\n\r\n" + name + "\r\n";
        const auto source = CreateOpaqueSource(directory, false, name, listed);
        auto session = MapArchiveSession::Open(source);
        RequireSuccess(session, "a name the editor cannot use does not close the map");
        Require(session.value->OpaqueMemberCount() == 1 && session.value->Members().size() == 1
            && session.value->HasMember("known.bin"), "only the usable name is offered");
        const auto target = directory.Path() / "saved.w3x";
        const std::vector<MemberReplacement> edits{{"known.bin", Bytes("changed")}};
        RequireSuccess(session.value->SaveCandidate(target, edits), "the map is saved");
        auto saved = Mpq::MpqArchive::OpenReadOnly(target);
        RequireSuccess(saved, "open the saved map");
        Require(saved.value->ReadFile("known.bin").value == std::optional(Bytes("changed"))
            && saved.value->ReadFile(name).value == std::optional(Bytes("secret-raw-12345"))
            && saved.value->ReadFile("(listfile)").value == std::optional(Bytes(listed)),
            "the file behind the unusable name and the list stay as they were");
        RequireSuccess(MapArchiveSession::Open(target), "the saved map opens again");
    }
    // 名字对不上任何文件：每个块都有名字，照常完整保存。
    TempDirectory directory;
    auto stale = MapArchiveSession::Open(CreateOpaqueSource(directory, false, "opaque.bin", "known.bin\r\nopaque.bin\r\n\xB1\xB3.bin\r\n背景.bin\r\n"));
    RequireSuccess(stale, "an unusable name of a file that is not there is ignored");
    Require(!stale.value->HasOpaqueMembers() && stale.value->Members().size() == 2, "every file has a name");
}

// 复制会话共用同一份成员正文；原会话销毁后副本仍可读，被移走的会话只是没有成员。
void TestCopiesShareMemberBytes() {
    TempDirectory directory;
    auto opened = MapArchiveSession::Open(CreateOpaqueSource(directory));
    Require(opened.Succeeded() && !opened.value->Members().empty(), "open the source");
    auto original = std::make_unique<MapArchiveSession>(std::move(*opened.value));
    Require(opened.value->Members().empty(), "a moved-from session lists no members");
    const auto copy = *original;
    Require(copy.Members().data() == original->Members().data() && copy.Members().size() == original->Members().size(),
        "a copy shares the immutable member bytes");
    const std::string name = copy.Members().front().name;
    const auto before = copy.Members().front().data;
    original.reset();
    const auto read = copy.ReadMember(name);
    Require(read.Succeeded() && *read.value == before, "the copy keeps the bytes alive on its own");
}

// 按名字读过的成员（含“没有”）记在会话里：同名再读不再核对整图；预算更小照常报错；来源变化后没读过的名字仍被拒绝。
// 打开时的归档目录能直接回答哪些名字不在，不用核对整图。
void TestExactReadIsRememberedForItsBaseline() {
    TempDirectory directory;
    const auto source = CreateOpaqueSource(directory);
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open remembered read fixture");
    const auto copy = *session.value;
    std::atomic<unsigned> full{0};
    DiagnosticTrace::Configure([&](std::string_view event) { if (event == "core-map-exact-proof-full-read") ++full; });
    struct ResetTrace { ~ResetTrace() { DiagnosticTrace::Configure({}); } } reset;
    const auto first = session.value->ReadExactMember("OPAQUE.BIN");
    RequireSuccess(first, "first exact read");
    const auto absent = session.value->ReadExactMember("absent.bin");
    RequireSuccess(absent, "first missing read");
    Require(first.value->present && first.value->bytes == Bytes("secret-raw-12345") && !absent.value->present
        && absent.value->name == "absent.bin" && absent.value->bytes.empty() && full == 2,
        "a file written moments ago is proven in full for each name");
    const auto again = copy.ReadExactMember("opaque.bin");
    RequireSuccess(again, "a copy shares the remembered members");
    const auto stillAbsent = session.value->ReadExactMember("absent.bin");
    Require(again.value->name == "opaque.bin" && again.value->bytes == first.value->bytes
        && stillAbsent.Succeeded() && stillAbsent.value && !stillAbsent.value->present && full == 2,
        "remembered members and absences need no second full read");
    TempDirectory savedDirectory; // 保存后换成新文件的会话同样按新文件的目录回答
    auto named = MapArchiveSession::Open(CreateSource(savedDirectory));
    RequireSuccess(named, "open a fully listed source");
    const auto saved = named.value->SaveCandidate(savedDirectory.Path() / "after.w3x", {});
    RequireSuccess(saved, "write the next baseline");
    const auto next = named.value->AfterSave(*saved.value, {});
    RequireSuccess(next, "rebase onto the written file");
    Require(session.value->OpenedDirectoryLacks("never.bin") && !session.value->OpenedDirectoryLacks("OPAQUE.BIN")
        && !session.value->OpenedDirectoryLacks("(listfile)") && !session.value->OpenedDirectoryLacks("(attributes)")
        && next.value->OpenedDirectoryLacks("never.bin") && full == 2,
        "the opened directory, also after a save, tells which names are not there, unlisted members included");
    ArchiveExactMemberLimits tight; tight.memberBytes = 15;
    Require(!session.value->ReadExactMember("opaque.bin", tight).value && full == 3, "a tighter budget still rejects the member");
    Require(!session.value->HasMember("opaque.bin") && !session.value->ReadMember("opaque.bin").Succeeded(),
        "remembering does not promote the member into the named inventory");
    Require(!session.value->ReadExactMember("(listfile)").value && !session.value->ReadExactMember("(attributes)").value,
        "reserved names stay rejected");
    { std::ofstream changed(source, std::ios::binary | std::ios::app); changed.put('\0'); Require(changed.good(), "change the source"); }
    const auto baseline = session.value->ReadExactMember("opaque.bin");
    Require(baseline.Succeeded() && baseline.value && baseline.value->bytes == first.value->bytes,
        "remembered bytes stay those of the opened baseline, like named members");
    Require(!session.value->ReadExactMember("known.bin").value && !session.value->ReadExactMember("known.bin").value
        && !session.value->VerifySourceUnchanged().Succeeded(), "a changed source rejects unread names and the failure is not remembered");
}

// 文件写完有一阵子了：整份核对过一次以后没人写过它，按名字读就不再重读整份。精确捕获照样每次核对；一被写过就看得出来。
void TestUnwrittenSourceIsReadInFullOnce() {
    TempDirectory directory;
    const auto source = CreateOpaqueSource(directory);
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open a settled source");
    std::atomic<unsigned> full{0};
    DiagnosticTrace::Configure([&](std::string_view event) { if (event == "core-map-exact-proof-full-read") ++full; });
    struct ResetTrace { ~ResetTrace() { DiagnosticTrace::Configure({}); } } reset;
    RequireSuccess(session.value->ReadExactMember("opaque.bin"), "read a member of the settled source");
    RequireSuccess(session.value->ReadExactMember("absent.bin"), "read a missing name of the settled source");
    const auto afterOpen = full.load();
    RequireSuccess(session.value->CaptureExactMembers(std::array{std::string("opaque.bin")}), "capture proves the source");
    Require(afterOpen <= 1 && full == afterOpen + 1, "named reads reuse the proof made while opening, captures never do");
    { std::ofstream changed(source, std::ios::binary | std::ios::in | std::ios::out); changed.seekp(-1, std::ios::end); changed.put('\x7f'); Require(changed.good(), "change one byte in place"); }
    Require(!session.value->ReadExactMember("known.bin").value && !session.value->CaptureExactMembers(std::array{std::string("opaque.bin")}).value,
        "a write that keeps the size is noticed at once");
}

// 经内存映射写文件时，“最后写入时间”当时不变。有这样的映射就每次整份核对，不靠时间。
void TestMappedWritesAreNotTrusted() {
    for (const bool mappedBefore : {false, true}) {
        TempDirectory directory;
        const auto source = CreateOpaqueSource(directory);
        const auto size = std::filesystem::file_size(source);
        std::this_thread::sleep_for(std::chrono::milliseconds(2200));
        struct Mapping {
            char* view = nullptr;
            void Open(const std::filesystem::path& path) { // 句柄都关掉、只剩映射：别的程序照样能以独占写的方式打开它
                const auto file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                const auto section = file == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
                view = section ? static_cast<char*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, 0)) : nullptr;
                if (section) CloseHandle(section);
                if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
                Require(view != nullptr, "map the source for writing");
            }
            ~Mapping() { if (view) UnmapViewOfFile(view); }
        } mapping;
        if (mappedBefore) mapping.Open(source);
        auto session = MapArchiveSession::Open(source);
        if (mappedBefore && !session.Succeeded()) { // 这样的文件系统不让带着可写映射打开，也就没有要防的
            Require(session.diagnostics.front().code == "SOURCE_LEASE_FAILED", "a mapped writer can only prevent the opening");
            continue;
        }
        RequireSuccess(session, "open a settled source");
        RequireSuccess(session.value->ReadExactMember("opaque.bin"), "read a member before the change");
        if (!mappedBefore) mapping.Open(source);
        const auto written = std::filesystem::last_write_time(source);
        mapping.view[size - 1] ^= 0x7f;
        Require(std::filesystem::last_write_time(source) == written, "the file time says nothing about it");
        Require(!session.value->ReadExactMember("known.bin").value && !session.value->VerifySourceUnchanged().Succeeded(), "a write through a mapping is noticed at once");
    }
}

void TestExactMemberCaptureDistinguishesOpaqueMissingAndEmpty() {
    TempDirectory directory;
    auto session = MapArchiveSession::Open(CreateOpaqueSource(directory));
    RequireSuccess(session, "open exact opaque fixture");
    const std::vector<std::string> names{"OPAQUE.BIN", "known.bin", "absent.bin"};
    const auto captured = session.value->CaptureExactMembers(names);
    RequireSuccess(captured, "capture known hashes beyond incomplete listfile");
    Require(captured.value->size() == names.size() && (*captured.value)[0].name == names[0] &&
        (*captured.value)[0].present && (*captured.value)[0].bytes == Bytes("secret-raw-12345") &&
        (*captured.value)[1].present && (*captured.value)[1].bytes == Bytes("old-known") &&
        !(*captured.value)[2].present && (*captured.value)[2].bytes.empty(), "exact batch freezes presence and owned bytes");
    Require(!session.value->HasMember("opaque.bin") && !session.value->ReadMember("opaque.bin").Succeeded() &&
        session.value->OpaqueMemberCount() == 1, "capture does not promote anonymous bytes into the named inventory");
    const auto identities = session.value->DescribeExactMemberIdentities(session.value->SourceSha256(), names);
    RequireSuccess(identities, "describe exact known hashes omitted from listfile");
    Require(identities.value->sourceSha256 == session.value->SourceSha256() && identities.value->members.size() == 3 &&
        identities.value->members[0].name == names[0] && identities.value->members[0].present &&
        identities.value->members[0].byteSize == 16 && identities.value->members[0].sha256 == Sha256Text("secret-raw-12345").value &&
        !identities.value->members[2].present && !identities.value->members[2].byteSize && !identities.value->members[2].sha256,
        "identities own order, bytes and digest while Missing has no invented size or digest");
    for (const auto& expected : {std::string{}, std::string(64, 'x'), std::string(64, '0')})
        Require(!session.value->DescribeExactMemberIdentities(expected, names).value, "invalid or stale expected source cannot describe members");
    const std::vector<std::vector<std::string>> invalid{{"known.bin", "KNOWN.BIN"},
        {"a/b", "a\\b"}, {"../x"}, {"(listfile)"}, {"(attributes)"}, {"(signature)"}};
    Require(session.value->PinSourceForExactCaptures().Succeeded(), "pin the opaque source for bounded capture checks");
    for (const auto& request : invalid) Require(!session.value->CaptureExactMembers(request).value,
        "unsafe duplicate or reserved query must not produce a partial capture");
    ArchiveExactMemberLimits limits;
    limits.totalBytes = 20;
    Require(!session.value->CaptureExactMembers(names, limits).value, "cumulative bytes checked before reading next member");
    Require(!session.value->DescribeExactMemberIdentities(session.value->SourceSha256(), names, limits).value,
        "identity query propagates a later member budget failure without returning earlier partial identities");
    limits = {}; limits.memberBytes = 15;
    Require(!session.value->CaptureExactMembers(names, limits).value, "single-member input/output budget enforced");
    limits = {}; limits.memberCount = 2;
    Require(!session.value->CaptureExactMembers(names, limits).value, "count budget enforced");
    limits = {}; limits.pathBytes = 9;
    Require(!session.value->CaptureExactMembers(names, limits).value, "path budget enforced");
    limits = {}; limits.totalPathBytes = 10;
    Require(!session.value->CaptureExactMembers(names, limits).value, "cumulative path budget enforced");
    limits = {}; ++limits.memberCount;
    Require(!session.value->CaptureExactMembers(names, limits).value, "hard budget cannot be widened");
    auto complete = MapArchiveSession::Open(CreateSource(directory));
    RequireSuccess(complete, "open exact complete fixture");
    limits = {}; limits.totalBytes = 0; limits.memberBytes = 0;
    const auto empty = complete.value->CaptureExactMembers(std::vector<std::string>{"imports/empty.bin", "absent.bin"}, limits);
    RequireSuccess(empty, "zero budget captures only empty or missing members");
    Require((*empty.value)[0].present && (*empty.value)[0].bytes.empty() && !(*empty.value)[1].present,
        "present zero-length member remains distinct from true absence");
    const auto emptyIdentity = complete.value->DescribeExactMemberIdentities(complete.value->SourceSha256(),
        std::vector<std::string>{"imports/empty.bin", "absent.bin"}, limits);
    RequireSuccess(emptyIdentity, "zero retained budget still describes a true empty file");
    Require(emptyIdentity.value->members[0].present && emptyIdentity.value->members[0].byteSize == 0 &&
        emptyIdentity.value->members[0].sha256 == Sha256Text("").value && !emptyIdentity.value->members[1].sha256,
        "empty contents have their standard SHA-256, distinct from unknown Missing identity");
    RequireSuccess(complete.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"}),
        "complete named archive uses the same exact capture path");
}

void TestExactCaptureLeaseIsOwnedAndKeepsRealReadback() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto pinned = MapArchiveSession::Open(source);
    RequireSuccess(pinned, "open capture lease source");
    auto unpinned = *pinned.value;
    Require(pinned.value->PinSourceForExactCaptures().Succeeded(), "hash and pin the actual source");
    const auto writerBlocked = [](const std::filesystem::path& path) {
        const auto writer = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const auto error = GetLastError();
        if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
        return writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION;
    };
    {
        auto copy = *pinned.value;
        pinned.value.reset();
        Require(writerBlocked(source), "copied snapshot retains the no-write source lease");
        const auto actual = copy.CaptureExactMembers(std::vector<std::string>{"war3map.j", "absent.bin"});
        RequireSuccess(actual, "pinned capture still reads exact actual members");
        Require(actual.value->front().bytes == Bytes("existing-script") && !actual.value->back().present,
            "lease preserves exact bytes and true negative presence");
        Require(copy.VerifySourceUnchanged().Succeeded(), "same immutable lease verifies the actual source identity");
        std::uint64_t hashBytes = 0; unsigned hashSamples = 0;
        ProjectSaveControl observed([&](ProjectSaveStage stage, std::uint64_t bytes) {
            if (stage == ProjectSaveStage::Hash) { hashBytes = bytes; ++hashSamples; }
        });
        Require(copy.VerifySourceUnchanged(&observed).Succeeded() && hashSamples >= 2
            && hashBytes == std::filesystem::file_size(source), "observed verification retains real full-file hashing byte progress");
        ProjectSaveControl cancelled;
        Require(cancelled.RequestCancellation(), "request cancellation of the owned verification");
        const auto cancelledProof = copy.VerifySourceUnchanged(&cancelled);
        Require(!cancelledProof.Succeeded() && !cancelledProof.diagnostics.empty()
            && cancelledProof.diagnostics.front().code == kProjectSaveCancelledCode,
            "pinned source verification cannot bypass requested cancellation");
        const auto candidate = copy.SaveCandidate(directory.Path() / "leased.w3x", {});
        RequireSuccess(candidate, "leased source saves through the normal complete verification path");
        auto next = copy.AfterSave(*candidate.value, {});
        RequireSuccess(next, "saved source is truly hashed before acquiring its own readback lease");
        Require(writerBlocked(candidate.value->path), "saved readback source cannot change between exact checks");
        RequireSuccess(next.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"}), "read actual saved member under its lease");
        auto forged = *candidate.value; forged.sha256.front() = forged.sha256.front() == '0' ? '1' : '0';
        Require(!copy.AfterSave(forged, {}).Succeeded(), "pinned source does not bypass actual saved archive SHA verification");
        const auto equalReplacement = directory.Path() / "equal-saved.w3x";
        Require(std::filesystem::copy_file(candidate.value->path, equalReplacement), "copy equal saved bytes");
        Require(ReplaceFileW(candidate.value->path.c_str(), equalReplacement.c_str(), nullptr,
            REPLACEFILE_WRITE_THROUGH | REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr) != 0,
            "replace actual saved path while readback proof is held");
        Require(!next.value->VerifySourceUnchanged().Succeeded()
            && !next.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"}).Succeeded(),
            "saved readback proof cannot follow an equal-byte replacement at a new file ID");
    }
    {
        std::ofstream changed(source, std::ios::binary | std::ios::app);
        changed.put('\0');
        Require(changed.good(), "last owned lease releases the source for an external change");
    }
    Require(!unpinned.PinSourceForExactCaptures().Succeeded(), "new lease must hash again and reject a changed source");
    Require(!unpinned.CaptureExactMembers(std::vector<std::string>{"war3map.j"}).Succeeded(),
        "failed pin cannot leave a reusable digest behind");
}

void RequireNoSavingTemporary(const std::filesystem::path& directory);
void TestPinnedAtomicReplaceKeepsIdentityAndVerifiedBackup() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto before = ReadBytes(source);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open pinned atomic source");
    Require(opened.value->PinSourceForExactCaptures().Succeeded(), "pin source content without blocking atomic replacement");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("pinned-atomic-script")}};
    const auto saved = opened.value->SaveInPlace(edits);
    RequireSuccess(saved, "pinned save uses the normal atomic publisher");
    Require(ReadBytes(saved.value->backup) == before, "atomic save retains a verified complete original backup");
    Require(!opened.value->VerifySourceUnchanged().Succeeded(), "old content lease cannot authorize the replacement file identity");
    auto next = opened.value->AfterSave(saved.value->written, edits);
    RequireSuccess(next, "pin the actually verified new file for readback");
    Require(next.value->ReadMember("war3map.j").value == std::optional(Bytes("pinned-atomic-script")), "new source contains the requested script");
    next.value->ReleaseSourceCaptureLease();
    const auto writer = CreateFileW(source.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(writer != INVALID_HANDLE_VALUE, "releasing the saved baseline leaves no direct-write lock");
    CloseHandle(writer);
    RequireNoSavingTemporary(directory.Path());

    TempDirectory equalDirectory;
    const auto original = CreateSource(equalDirectory);
    auto equal = MapArchiveSession::Open(original); RequireSuccess(equal, "open equal-byte swap source");
    Require(equal.value->PinSourceForExactCaptures().Succeeded(), "pin equal-byte swap source");
    const auto replacement = equalDirectory.Path() / "replacement.w3x";
    Require(std::filesystem::copy_file(original, replacement), "create independent equal-byte replacement");
    const bool replaced = ReplaceFileW(original.c_str(), replacement.c_str(), nullptr,
        REPLACEFILE_WRITE_THROUGH | REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr) != 0;
    const auto replaceError = replaced ? ERROR_SUCCESS : GetLastError();
    Require(replaced, "perform the publisher's actual equal-byte replacement, Win32=" + std::to_string(replaceError));
    const auto stale = equal.value->VerifySourceUnchanged();
    Require(!stale.Succeeded() && stale.diagnostics.front().code == "SOURCE_REPLACED", "matching bytes cannot bypass a replaced file ID");
    Require(!equal.value->PinSourceForExactCaptures().Succeeded(), "idempotent pin also checks the current path identity");
}

void TestExactCaptureLeaseDoesNotTrustWritableMappings() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    struct Mapping {
        HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
        void* view = nullptr;
        ~Mapping() {
            if (view) UnmapViewOfFile(view);
            if (mapping) CloseHandle(mapping);
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        }
    } mapped;
    mapped.file = CreateFileW(source.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(mapped.file != INVALID_HANDLE_VALUE, "open own preexisting mapped writer");
    LARGE_INTEGER length{}; Require(GetFileSizeEx(mapped.file, &length) && length.QuadPart > 0, "mapped source size");
    mapped.mapping = CreateFileMappingW(mapped.file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    Require(mapped.mapping != nullptr, "create own writable section");
    mapped.view = MapViewOfFile(mapped.mapping, FILE_MAP_WRITE, 0, 0, 0);
    Require(mapped.view != nullptr, "retain an actual writable view");
    CloseHandle(mapped.file); mapped.file = INVALID_HANDLE_VALUE;
    auto opened = MapArchiveSession::Open(source);
    if (!opened.Succeeded()) {
        Require(opened.diagnostics.front().code == "SOURCE_LEASE_FAILED", "mapped writer can only prevent source lease acquisition");
        return;
    }
    Require(opened.value->PinSourceForExactCaptures().Succeeded(), "unsupported read cache keeps original full hashing available");
    auto* bytes = static_cast<volatile unsigned char*>(mapped.view);
    const auto last = static_cast<std::size_t>(length.QuadPart - 1);
    const auto previous = bytes[last]; bytes[last] = previous ^ 1;
    MemoryBarrier();
    const auto actual = opened.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"});
    Require(!actual.Succeeded() && !actual.value && actual.diagnostics.front().code == "SOURCE_CHANGED",
        "persistent writable mapping cannot reuse a stale whole-source digest even for an unchanged queried member");
    Require(!opened.value->VerifySourceUnchanged().Succeeded(), "source verification also rehashes when a writable mapping prevents read-cache qualification");
}

void TestParallelDecodeKeepsEveryMemberExact() {
    TempDirectory scratch;
    const auto path = scratch.Path() / "many.mpq";
    std::vector<MapArchiveMember> members;
    for (int index = 0; index < 64; ++index) {
        std::string body(static_cast<std::size_t>(700 + index * 211), static_cast<char>('a' + index % 26));
        body += std::to_string(index * 7919);
        members.push_back({"part\\m" + std::to_string(index) + ".txt", Bytes(body)});
    }
    Require(WriteVerifiedArchive(path, members).Succeeded(), "write many-member fixture");
    // 多次打开：多线程解压的结果每次都和写入一致，不串成员。
    for (int round = 0; round < 3; ++round) {
        auto opened = MapArchiveSession::Open(path); RequireSuccess(opened, "open many-member fixture");
        Require(opened.value->Members().size() == members.size(), "every member decoded once");
        for (const auto& member : members)
            Require(opened.value->ReadMember(member.name).value == std::optional{member.data}, "member bytes survive parallel decode");
    }
}

void TestOpenCanKeepSourceProofForCatalogCapture() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto plain = MapArchiveSession::Open(source); RequireSuccess(plain, "plain open for kept proof");
    Require(!plain.value->HasSourceCaptureLease(), "default open never leaves an interactive baseline holding the source lease");
    std::vector<std::string> events;
    auto kept = MapArchiveSession::Open(source, nullptr, [&](std::string_view event) { events.emplace_back(event); }, true);
    RequireSuccess(kept, "open keeping the source proof");
    const bool reused = std::find(events.begin(), events.end(), "open-snapshot-proof-reused") != events.end();
    // 只保留在散列前取得且到末尾仍稳定的租约（复用了散列时才可能保留；租约恰在末尾失效时可以不保留）。
    Require(!kept.value->HasSourceCaptureLease() || reused, "a kept lease only exists when the open reused its own full hash");
    Require(kept.value->SourceSha256() == plain.value->SourceSha256(), "kept proof keeps the same source identity");
    RequireSuccess(kept.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"}), "exact capture after kept proof");
    kept.value->ReleaseSourceCaptureLease();
    Require(!kept.value->HasSourceCaptureLease(), "release drops the kept lease");
    const HANDLE writer = CreateFileW(source.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(writer != INVALID_HANDLE_VALUE, "after release other tools can write the map again");
    CloseHandle(writer);
}

void TestSavedCaptureLeaseDoesNotTrustWritableMappings() {
    TempDirectory directory;
    auto source = MapArchiveSession::Open(CreateSource(directory)); RequireSuccess(source, "open saved mapping source");
    Require(source.value->PinSourceForExactCaptures().Succeeded(), "pin original source before saved mapping test");
    const auto written = source.value->SaveCandidate(directory.Path() / "saved.w3x", {});
    RequireSuccess(written, "write real saved mapping candidate");
    struct Mapping {
        HANDLE file = INVALID_HANDLE_VALUE, section = nullptr;
        void* view = nullptr;
        ~Mapping() {
            if (view) UnmapViewOfFile(view);
            if (section) CloseHandle(section);
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        }
    } mapped;
    mapped.file = CreateFileW(written.value->path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(mapped.file != INVALID_HANDLE_VALUE, "open saved candidate writable section source");
    mapped.section = CreateFileMappingW(mapped.file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    Require(mapped.section != nullptr, "create saved candidate writable section");
    mapped.view = MapViewOfFile(mapped.section, FILE_MAP_WRITE, 0, 0, 0);
    Require(mapped.view != nullptr, "retain saved candidate writable view");
    CloseHandle(mapped.file); mapped.file = INVALID_HANDLE_VALUE;
    auto next = source.value->AfterSave(*written.value, {});
    if (!next.Succeeded()) {
        Require(next.diagnostics.front().code == "SOURCE_LEASE_FAILED", "mapping can prevent readback lease acquisition");
        return;
    }
    auto* bytes = static_cast<volatile unsigned char*>(mapped.view);
    bytes[128] = bytes[128] ^ 1; // 只改原创外头，不改变被查询成员。
    MemoryBarrier();
    const auto capture = next.value->CaptureExactMembers(std::vector<std::string>{"war3map.j"});
    Require(!capture.Succeeded() && !capture.value && capture.diagnostics.front().code == "SOURCE_CHANGED",
        "saved cache still hashes when a preexisting writable mapping prevents proof qualification");
    next.value.reset();
    const auto tampered = source.value->AfterSave(*written.value, {});
    Require(!tampered.Succeeded() && !tampered.value && tampered.diagnostics.front().code == "SAVED_FILE_CHANGED",
        "actual full saved SHA remains mandatory even when the receipt supplies the lease label");
}

// 手工构造的原创归档：哈希项 locale/platform 字段取给定值，(attributes) 与 (signature)
// 存在但不写进 (listfile)，与世界编辑器保存的地图形态一致。
std::filesystem::path CreateMetadataSource(
    const TempDirectory& directory, std::uint32_t localePlatform, std::string_view fileName) {
    const auto& crypt = Mpq::MpqCrypt::Instance();
    const std::vector<MapArchiveMember> blocks{{"known.bin", Bytes("old-known")},
        {"(attributes)", Bytes("stale-crc-table")}, {"(signature)", Bytes("weak-signature-bytes")},
        {"(listfile)", Bytes("known.bin\r\n")}};
    constexpr std::uint32_t hashCount = 8;
    const auto blockCount = static_cast<std::uint32_t>(blocks.size());
    std::uint32_t dataSize = 0;
    for (const auto& block : blocks) dataSize += static_cast<std::uint32_t>(block.data.size());
    const std::uint32_t hashPos = 32 + dataSize;
    const std::uint32_t blockPos = hashPos + hashCount * 16;
    const std::uint32_t archiveSize = blockPos + blockCount * 16;
    std::vector<std::byte> bytes(archiveSize);
    PutU32(bytes, 0, 0x1A51504D); PutU32(bytes, 4, 32); PutU32(bytes, 8, archiveSize);
    PutU32(bytes, 12, 0x00030000); PutU32(bytes, 16, hashPos); PutU32(bytes, 20, blockPos);
    PutU32(bytes, 24, hashCount); PutU32(bytes, 28, blockCount);
    std::fill(bytes.begin() + hashPos, bytes.begin() + blockPos, std::byte{0xFF});
    std::uint32_t position = 32;
    for (std::uint32_t index = 0; index < blockCount; ++index) {
        const auto& block = blocks[index];
        std::copy(block.data.begin(), block.data.end(), bytes.begin() + position);
        std::uint32_t bucket = crypt.HashString(block.name, Mpq::MpqCrypt::HashType::TableOffset) & (hashCount - 1);
        for (;; bucket = (bucket + 1) & (hashCount - 1)) {
            const auto at = hashPos + bucket * 16;
            std::uint32_t current = 0;
            std::memcpy(&current, bytes.data() + at + 12, 4);
            if (current != 0xFFFFFFFF) continue;
            PutU32(bytes, at, crypt.HashString(block.name, Mpq::MpqCrypt::HashType::NameA));
            PutU32(bytes, at + 4, crypt.HashString(block.name, Mpq::MpqCrypt::HashType::NameB));
            PutU32(bytes, at + 8, localePlatform); PutU32(bytes, at + 12, index);
            break;
        }
        const auto size = static_cast<std::uint32_t>(block.data.size());
        PutU32(bytes, blockPos + index * 16, position); PutU32(bytes, blockPos + index * 16 + 4, size);
        PutU32(bytes, blockPos + index * 16 + 8, size);
        PutU32(bytes, blockPos + index * 16 + 12, Mpq::kFileExists | Mpq::kFileSingleUnit);
        position += size;
    }
    crypt.EncryptBlock(bytes.data() + hashPos, hashCount * 16,
        crypt.HashString("(hash table)", Mpq::MpqCrypt::HashType::FileKey));
    crypt.EncryptBlock(bytes.data() + blockPos, blockCount * 16,
        crypt.HashString("(block table)", Mpq::MpqCrypt::HashType::FileKey));
    const auto path = directory.Path() / std::string(fileName);
    { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    return path;
}

void TestReservedPlatformByteAndMetadataMembers() {
    TempDirectory directory;
    // platform 字节 0、reserved 字节 0xFF：locale/platform 字段按小端 u32 为 0xFF000000。
    const auto source = CreateMetadataSource(directory, 0xFF000000u, "metadata-source.w3x");
    auto archive = Mpq::MpqArchive::OpenReadOnly(source);
    RequireSuccess(archive, "open metadata fixture");
    const auto strict = archive.value->ListFilesStrict();
    RequireSuccess(strict, "reserved byte and unlisted metadata pass strict inventory");
    Require(strict.value->size() == 4, "strict inventory names every block including metadata");
    auto session = MapArchiveSession::Open(source);
    RequireSuccess(session, "open metadata session");
    Require(!session.value->HasOpaqueMembers(), "metadata members are named, not opaque");
    Require(session.value->Members().size() == 1, "metadata excluded from editable members");
    Require(session.value->MetadataMembers().size() == 2, "metadata members reported");
    Require(!session.value->HasMember("(attributes)"), "metadata not exposed as editable member");
    const auto target = directory.Path() / "metadata-candidate.w3x";
    const std::vector<MemberReplacement> edits{{"known.bin", Bytes("new-known")}};
    const auto saved = session.value->SaveCandidate(target, edits);
    RequireSuccess(saved, "rebuild drops stale metadata");
    Require(saved.value->memberCount == 1, "receipt counts only rebuilt members");
    auto candidate = Mpq::MpqArchive::OpenReadOnly(target);
    RequireSuccess(candidate, "reopen metadata candidate");
    Require(!candidate.value->HasFile("(attributes)") && !candidate.value->HasFile("(signature)"),
        "stale metadata is not written");
    Require(candidate.value->ReadFile("known.bin").value == std::optional(Bytes("new-known")), "replacement readable");
    const auto rejected = directory.Path() / "metadata-replace.w3x";
    const std::vector<MemberReplacement> metadataEdit{{"(ATTRIBUTES)", Bytes("forged")}};
    Require(!session.value->SaveCandidate(rejected, metadataEdit).Succeeded() && !std::filesystem::exists(rejected),
        "metadata members cannot be replaced");
    // platform 字节非零仍然 fail-closed。
    const auto platformSource = CreateMetadataSource(directory, 0x00010000u, "platform-source.w3x");
    auto platformArchive = Mpq::MpqArchive::OpenReadOnly(platformSource);
    RequireSuccess(platformArchive, "open platform fixture");
    const auto platformStrict = platformArchive.value->ListFilesStrict();
    Require(!platformStrict.Succeeded() && std::any_of(platformStrict.diagnostics.begin(), platformStrict.diagnostics.end(),
        [](const Diagnostic& item) { return item.code == "HASH_ENTRY_UNSUPPORTED"; }), "non-zero platform byte rejected");
    RequireNoTemporary(directory.Path());
}

void TestIncompleteListAndTrailingData() {
    TempDirectory directory;
    // 有效可读取的单成员 MPQ，但没有 listfile，编辑会话必须拒绝。
    const auto& crypt = Mpq::MpqCrypt::Instance();
    constexpr std::uint32_t hashPosition = 36, blockPosition = 100, archiveSize = 116;
    std::vector<std::byte> bytes(archiveSize);
    PutU32(bytes, 0, 0x1A51504D); PutU32(bytes, 4, 32); PutU32(bytes, 8, archiveSize);
    PutU32(bytes, 12, 0x00030000); PutU32(bytes, 16, hashPosition); PutU32(bytes, 20, blockPosition);
    PutU32(bytes, 24, 4); PutU32(bytes, 28, 1); PutU32(bytes, 32, 0x11223344);
    std::fill(bytes.begin() + hashPosition, bytes.begin() + blockPosition, std::byte{0xFF});
    const auto bucket = crypt.HashString("war3map.w3e", Mpq::MpqCrypt::HashType::TableOffset) & 3;
    const auto entry = hashPosition + bucket * 16;
    PutU32(bytes, entry, crypt.HashString("war3map.w3e", Mpq::MpqCrypt::HashType::NameA));
    PutU32(bytes, entry + 4, crypt.HashString("war3map.w3e", Mpq::MpqCrypt::HashType::NameB));
    PutU32(bytes, entry + 8, 0); PutU32(bytes, entry + 12, 0);
    crypt.EncryptBlock(bytes.data() + hashPosition, 64, crypt.HashString("(hash table)", Mpq::MpqCrypt::HashType::FileKey));
    PutU32(bytes, blockPosition, 32); PutU32(bytes, blockPosition + 4, 4);
    PutU32(bytes, blockPosition + 8, 4); PutU32(bytes, blockPosition + 12, Mpq::kFileExists | Mpq::kFileSingleUnit);
    crypt.EncryptBlock(bytes.data() + blockPosition, 16, crypt.HashString("(block table)", Mpq::MpqCrypt::HashType::FileKey));
    const auto path = directory.Path() / "no-listfile.w3x";
    { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    auto loose = Mpq::MpqArchive::OpenReadOnly(path);
    RequireSuccess(loose, "loose reader accepts valid no-list fixture");
    Require(loose.value->ReadFile("war3map.w3e").Succeeded(), "fixture member can be decoded");
    const auto refusedOpen = MapArchiveSession::Open(path);
    Require(!refusedOpen.Succeeded() && refusedOpen.diagnostics.front().code == "LISTFILE_MISSING"
        && refusedOpen.diagnostics.front().message.find("没有文件清单") != std::string::npos,
        "incomplete inventory cannot become editable snapshot, and says so");
    Require(!MapArchiveSession::OpenScriptAudit(path).Succeeded(), "script audit still requires listfile");
    auto minimap = MapArchiveSession::OpenMinimapAudit(path);
    RequireSuccess(minimap, "fixed minimap snapshot accepts absent listfile");
    Require(minimap.value->Members().size() == 1 && minimap.value->HasMember("war3map.w3e")
        && !minimap.value->HasMember("(listfile)"), "only fixed requested member is captured");
    const std::array<std::string, 2> exactNames{"war3map.w3e", "war3map.wpm"};
    auto exact = minimap.value->CaptureExactMembers(exactNames);
    RequireSuccess(exact, "exact minimap dependencies also query without listfile");
    Require(exact.value->at(0).present && !exact.value->at(1).present
        && exact.value->at(0).bytes == *loose.value->ReadFile("war3map.w3e").value,
        "exact dependency preserves content and missing state");
    Require(!minimap.value->ReadMember("x.ai").Succeeded(), "opaque script stays outside read-only whitelist");
    const auto refused = minimap.value->SaveCandidate(directory.Path() / "forbidden.w3x", {});
    Require(!refused.Succeeded() && !std::filesystem::exists(directory.Path() / "forbidden.w3x"),
        "read-only query grants no save permission");
    Require(minimap.value->VerifySourceUnchanged().Succeeded(), "read-only source stays unchanged");
    auto invalid = bytes;
    const auto hashKey = crypt.HashString("(hash table)", Mpq::MpqCrypt::HashType::FileKey);
    crypt.DecryptBlock(invalid.data() + hashPosition, 64, hashKey);
    PutU32(invalid, entry + 8, 1); // 非零locale仍拒绝，包括明确名字的只读查询。
    crypt.EncryptBlock(invalid.data() + hashPosition, 64, hashKey);
    const auto invalidPath = directory.Path() / "no-listfile-invalid-locale.w3x";
    { std::ofstream file(invalidPath, std::ios::binary); file.write(reinterpret_cast<const char*>(invalid.data()), invalid.size()); }
    Require(!MapArchiveSession::OpenMinimapAudit(invalidPath).Succeeded(),
        "read-only no-listfile mode retains global hash validation");
    loose.value.reset();

    const auto source = CreateSource(directory);
    { std::ofstream file(source, std::ios::binary | std::ios::app); file << "unknown-trailer"; }
    Require(!MapArchiveSession::Open(source).Succeeded(), "unrecognized physical trailer must not be silently dropped");
}

void TestProjectWriterAndInvalidPrefix() {
    TempDirectory directory;
    const std::vector<MapArchiveMember> project{{"project.json", Bytes("{\"version\":1}")},
        {"baseline/source.w3x", Bytes("embedded-original")}, {"overlay/table/unit.ini", Bytes("[hfoo]\nname=\"test\"\n")}};
    const auto path = directory.Path() / "document.forge";
    RequireSuccess(WriteVerifiedArchive(path, project), "generic verified project writer");
    auto opened = MapArchiveSession::Open(path);
    RequireSuccess(opened, "open standalone project archive");
    for (const auto& member : project) Require(opened.value->ReadMember(member.name).value == std::optional(member.data), "project snapshot member preserved");
    const auto invalidPath = directory.Path() / "invalid-prefix.forge";
    Require(!WriteVerifiedArchive(invalidPath, project, Bytes("bad-prefix")).Succeeded(), "unaligned prefix must fail");
    Require(!std::filesystem::exists(invalidPath), "invalid writer input must never publish");
    RequireNoTemporary(directory.Path());
}

// 原地保存会在源目录写出 ".<主名>.saving-*" 临时候选；任何结果下都不得残留。
void RequireNoSavingTemporary(const std::filesystem::path& directory) {
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto name = entry.path().filename().wstring();
        Require(name.find(L".saving-") == std::wstring::npos, "in-place save leaked its temporary candidate");
    }
    RequireNoTemporary(directory);
}

std::vector<std::filesystem::path> DirectoryFiles(const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> files;
    if (!std::filesystem::exists(directory)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.is_regular_file()) files.push_back(entry.path().filename());
    }
    std::sort(files.begin(), files.end());
    return files;
}

void TestSaveInPlaceReplacesSourceAndKeepsBackup() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto originalBytes = ReadBytes(source);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open in-place fixture");
    const std::vector<MemberReplacement> edits{{"war3map.wtg", Bytes("in-place-wtg")},
        {"war3map.wct", Bytes("in-place-wct")}};
    const std::vector<std::string> removals{"imports/empty.bin"};
    const auto saved = opened.value->SaveInPlace(edits, removals);
    RequireSuccess(saved, "save in place");
    // 会话保存的是规范化后的最终路径（可能是长文件名而测试目录是 8.3 短名），按同一文件比较。
    Require(std::filesystem::equivalent(saved.value->written.path, source), "receipt names the source path");
    Require(saved.value->prunedBackups.empty(), "first save prunes nothing");
    const auto backupDirectory = directory.Path() / L"War3MapEditor Backups";
    Require(std::filesystem::equivalent(saved.value->backup.parent_path(), backupDirectory), "backup lands in default backup directory");
    Require(ReadBytes(saved.value->backup) == originalBytes, "backup holds the exact original bytes");
    Require(saved.value->written.sha256 == *Sha256File(source).value, "receipt hash matches replaced source");

    auto reopened = MapArchiveSession::Open(source);
    RequireSuccess(reopened, "reopen saved source");
    Require(reopened.value->ReadMember("war3map.wtg").value == std::optional(Bytes("in-place-wtg")), "WTG written back");
    Require(reopened.value->ReadMember("war3map.wct").value == std::optional(Bytes("in-place-wct")), "WCT written back");
    Require(!reopened.value->HasMember("imports/empty.bin"), "removal applied");
    Require(reopened.value->ReadMember("unknown/opaque.bin").value
        == std::optional(std::vector<std::byte>{std::byte{0}, std::byte{0xFF}, std::byte{0x91}}), "untouched member preserved");
    Require(std::equal(reopened.value->Prefix().begin(), reopened.value->Prefix().end(), Prefix().begin()), "prefix preserved");
    // 旧会话的基线指向被替换掉的文件对象，不能再用于保存。
    Require(!opened.value->VerifySourceUnchanged().Succeeded(), "stale session detects replaced source");
    RequireNoSavingTemporary(directory.Path());

    // 第二次写回（在新会话上）：备份目录依次保留原图与第一次保存的结果。
    const auto firstSavedBytes = ReadBytes(source);
    const std::vector<MemberReplacement> second{{"war3map.j", Bytes("second-script")}};
    const auto again = reopened.value->SaveInPlace(second);
    RequireSuccess(again, "second in-place save");
    Require(again.value->backup != saved.value->backup, "second backup gets a distinct name");
    Require(ReadBytes(again.value->backup) == firstSavedBytes, "second backup holds first saved bytes");
    Require(DirectoryFiles(backupDirectory).size() == 2, "two backups kept");
    RequireNoSavingTemporary(directory.Path());
}

void TestSaveInPlaceRejectsExternallyChangedSource() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open external-change in-place fixture");
    {
        std::fstream file(source, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(20); file.put('x');
    }
    const auto changedBytes = ReadBytes(source);
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("must-not-land")}};
    Require(!opened.value->SaveInPlace(edits).Succeeded(), "externally changed source blocks write-back");
    Require(ReadBytes(source) == changedBytes, "external bytes left untouched");
    Require(DirectoryFiles(directory.Path() / L"War3MapEditor Backups").empty(), "no backup created on rejection");
    RequireNoSavingTemporary(directory.Path());
}

void TestSaveInPlacePrunesOnlyOwnBackups() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto backupDirectory = directory.Path() / L"custom-backups";
    std::filesystem::create_directories(backupDirectory);
    const auto touch = [&backupDirectory](const std::wstring& name) {
        std::ofstream file(backupDirectory / name, std::ios::binary);
        file << "old";
    };
    // 历史名称无法证明是本服务拥有的文件，必须全部保留。
    for (int day = 1; day <= 4; ++day) touch(L"source.2020010" + std::to_wstring(day) + L"-000000.w3x");
    touch(L"SOURCE.20200104-000000-2.W3X");
    // 不符合规则的文件：主名不同、时间戳格式不对、扩展名不同、后缀不是数字。
    const std::vector<std::wstring> foreign{L"other.20200101-000000.w3x", L"source.2020-01-01.w3x",
        L"source.20200101-000000.w3m", L"source.20200101-000000-x.w3x", L"source.20200101000000.w3x",
        L"source.backup.w3x", L"notes.txt"};
    for (const auto& name : foreign) touch(name);

    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open prune fixture");
    InPlaceSaveOptions options;
    options.backupDirectory = backupDirectory;
    options.keepBackups = 2;
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("pruned-script")}};
    std::vector<std::filesystem::path> owned;
    for (int index = 0; index < 4; ++index) {
        const auto saved = opened.value->SaveInPlace(edits, {}, options);
        RequireSuccess(saved, "save with pruning");
        Require(std::filesystem::equivalent(saved.value->backup.parent_path(), backupDirectory), "custom backup directory honoured");
        owned.push_back(saved.value->backup);
        Require(saved.value->prunedBackups.size() == (index >= 2 ? 1u : 0u), "only oldest owned backup pruned");
        if (index >= 2) Require(saved.value->prunedBackups.front() == owned[static_cast<std::size_t>(index - 2)], "oldest owned identity selected");
        opened = MapArchiveSession::Open(source);
        RequireSuccess(opened, "reopen pruning source");
    }
    const auto remaining = DirectoryFiles(backupDirectory);
    const auto has = [&remaining](const std::wstring& name) {
        return std::any_of(remaining.begin(), remaining.end(),
            [&name](const std::filesystem::path& item) { return item.wstring() == name; });
    };
    Require(has(owned[2].filename().wstring()) && has(owned[3].filename().wstring()), "two latest owned backups kept");
    Require(!std::filesystem::exists(owned[0]) && !std::filesystem::exists(owned[1]), "older owned backups removed");
    for (int day = 1; day <= 4; ++day) Require(has(L"source.2020010" + std::to_wstring(day) + L"-000000.w3x"), "legacy named file kept");
    Require(has(L"SOURCE.20200104-000000-2.W3X"), "legacy suffixed name kept");
    for (const auto& name : foreign) Require(has(name), "foreign file must never be pruned");
    RequireNoSavingTemporary(directory.Path());
}

void TestSaveInPlaceSeparatesSameNamedSourcesAndSupportsUnlimitedRetention() {
    TempDirectory firstDirectory, secondDirectory, backups;
    const auto first = CreateSource(firstDirectory), second = CreateSource(secondDirectory);
    InPlaceSaveOptions options;
    options.backupDirectory = backups.Path();
    options.keepBackups = 0;
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("same-name-edited")}};
    std::vector<std::filesystem::path> firstBackups, secondBackups;
    const auto save = [&options, &edits](const std::filesystem::path& source) {
        const auto opened = MapArchiveSession::Open(source);
        RequireSuccess(opened, "open same-name source");
        const auto saved = opened.value->SaveInPlace(edits, {}, options);
        RequireSuccess(saved, "save same-name source");
        return *saved.value;
    };
    for (int index = 0; index < 3; ++index) {
        const auto savedFirst = save(first), savedSecond = save(second);
        Require(savedFirst.prunedBackups.empty() && savedSecond.prunedBackups.empty(), "zero retention count means unlimited");
        firstBackups.push_back(savedFirst.backup);
        secondBackups.push_back(savedSecond.backup);
    }
    Require(DirectoryFiles(backups.Path()).size() == 6, "all six unlimited backups retained");
    options.keepBackups = 1;
    const auto saved = save(first);
    Require(saved.prunedBackups.size() == 3, "retention applies only to first source identity");
    for (const auto& path : firstBackups) Require(!std::filesystem::exists(path), "first-source old backup pruned");
    for (const auto& path : secondBackups) Require(std::filesystem::exists(path), "same-named second source preserved");
    RequireNoSavingTemporary(firstDirectory.Path());
    RequireNoSavingTemporary(secondDirectory.Path());
}

void TestSaveInPlacePreservesChangedBackupsAndInvalidOwnership() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    InPlaceSaveOptions options;
    options.backupDirectory = directory.Path() / L"owned-backups";
    options.keepBackups = 0;
    const auto save = [&] {
        const auto opened = MapArchiveSession::Open(source);
        RequireSuccess(opened, "open changed backup fixture");
        const auto saved = opened.value->SaveInPlace({}, {}, options);
        RequireSuccess(saved, "save changed backup fixture");
        return saved;
    };
    const auto changed = save().value->backup;
    {
        std::fstream file(changed, std::ios::binary | std::ios::in | std::ios::out);
        Require(file.good(), "open backup for user edit");
        file.seekp(20); file.put('x');
    }
    const auto changedBytes = ReadBytes(changed);
    const auto invalid = save().value->backup;
    const auto invalidReceipt = options.backupDirectory / L".forge-backup-owners" / (invalid.filename().wstring() + L".json");
    {
        std::ofstream file(invalidReceipt, std::ios::binary | std::ios::trunc);
        file << "{}";
    }
    const auto invalidBytes = ReadBytes(invalid);
    const auto replaced = save().value->backup;
    const auto replacedBytes = ReadBytes(replaced);
    const auto held = directory.Path() / L"user-moved-backup.w3x";
    std::filesystem::rename(replaced, held);
    std::filesystem::copy_file(held, replaced); // 相同内容，但已经不是归属记录绑定的文件对象。
    options.keepBackups = 1;
    const auto last = save();
    Require(last.value->prunedBackups.empty(), "changed or invalid-ownership backups never pruned");
    Require(ReadBytes(changed) == changedBytes && ReadBytes(invalid) == invalidBytes
        && ReadBytes(replaced) == replacedBytes, "all unconfirmed user backup objects preserved");
    Require(std::any_of(last.diagnostics.begin(), last.diagnostics.end(),
        [](const Diagnostic& item) { return item.severity == DiagnosticSeverity::Warning && item.code == "BACKUP_PRUNE_SKIPPED"; }),
        "uncertain ownership cleanup returns a warning after successful save");
    RequireNoSavingTemporary(directory.Path());
}

void TestSaveInPlaceRejectsBackupFilePathBeforeSourceChange() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto bytes = ReadBytes(source);
    const auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open invalid backup directory fixture");
    InPlaceSaveOptions options;
    options.backupDirectory = source;
    Require(!opened.value->SaveInPlace({}, {}, options).Succeeded(), "a file cannot serve as backup directory");
    Require(ReadBytes(source) == bytes, "invalid backup path leaves source unchanged");
    RequireNoSavingTemporary(directory.Path());
}

void TestSaveInPlaceCrossVolumeBackup() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open cross-volume source");
    // CTest 在构建目录执行；TEMP 与构建目录异卷时覆盖真正跨卷写入。
    // 同卷环境明确跳过，不能把普通自选目录测试当成跨卷证据。
    const auto otherRoot = std::filesystem::current_path();
    const HANDLE sourceHandle = CreateFileW(source.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const HANDLE directoryHandle = CreateFileW(otherRoot.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION sourceInfo{}, directoryInfo{};
    const bool known = sourceHandle != INVALID_HANDLE_VALUE && directoryHandle != INVALID_HANDLE_VALUE
        && GetFileInformationByHandle(sourceHandle, &sourceInfo) && GetFileInformationByHandle(directoryHandle, &directoryInfo);
    if (sourceHandle != INVALID_HANDLE_VALUE) CloseHandle(sourceHandle);
    if (directoryHandle != INVALID_HANDLE_VALUE) CloseHandle(directoryHandle);
    Require(known, "cross-volume fixture root identities available");
    if (sourceInfo.dwVolumeSerialNumber == directoryInfo.dwVolumeSerialNumber) {
        std::cout << "SKIP cross-volume backup: TEMP and current build directory share one volume\n";
        return;
    }
    TempDirectory backups(otherRoot);
    InPlaceSaveOptions options;
    options.backupDirectory = backups.Path();
    const auto original = ReadBytes(source);
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("cross-volume-edited")}};
    const auto saved = opened.value->SaveInPlace(edits, {}, options);
    RequireSuccess(saved, "save to a genuinely different backup volume");
    Require(ReadBytes(saved.value->backup) == original, "cross-volume backup matches original bytes");
    Require(std::filesystem::equivalent(saved.value->backup.parent_path(), backups.Path()), "cross-volume directory honored");
    Require(*Sha256File(source).value == saved.value->written.sha256, "cross-volume save commits verified candidate");
    RequireNoSavingTemporary(directory.Path());
    std::cout << "PASS cross-volume backup: sourceVolume=" << sourceInfo.dwVolumeSerialNumber
        << " backupVolume=" << directoryInfo.dwVolumeSerialNumber << " source=" << source
        << " backupRoot=" << backups.Path() << '\n';
}

void TestSaveInPlaceWithLongBackupOwnershipPaths() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open short source with long backup path");
    Require(opened.value->SourcePath().wstring().size() < MAX_PATH, "long-path fixture keeps original source short");
    auto backups = opened.value->SourcePath().parent_path() / L"long-custom-backups";
    while (backups.wstring().size() < 220) backups /= L"backup-component-0123456789";
    const auto api = [](const std::filesystem::path& path) {
        auto normalized = path.lexically_normal(); normalized.make_preferred();
        const auto name = normalized.wstring();
        return std::filesystem::path(name.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + name.substr(2) : L"\\\\?\\" + name);
    };
    InPlaceSaveOptions options;
    options.backupDirectory = backups;
    options.keepBackups = 1;
    std::vector<std::filesystem::path> savedBackups;
    for (int index = 0; index < 3; ++index) {
        const auto original = ReadBytes(source);
        const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("long-path-script-" + std::to_string(index))}};
        const auto saved = opened.value->SaveInPlace(edits, {}, options);
        RequireSuccess(saved, "save with backup and ownership receipt beyond MAX_PATH");
        const auto receipt = saved.value->backup.parent_path() / L".forge-backup-owners" / (saved.value->backup.filename().wstring() + L".json");
        Require(saved.value->backup.wstring().size() >= MAX_PATH && receipt.wstring().size() >= MAX_PATH,
            "actual backup and ownership receipt really exceed MAX_PATH");
        Require(!saved.value->backup.wstring().starts_with(L"\\\\?\\"), "user backup receipt preserves ordinary canonical path semantics");
        Require(ReadBytes(api(saved.value->backup)) == original, "long backup path holds exact original bytes");
        Require(!ReadBytes(api(receipt)).empty(), "long ownership receipt created and flushed");
        Require(saved.value->prunedBackups.size() == (index == 0 ? 0u : 1u), "long ownership paths support retention pruning");
        if (index != 0) Require(saved.value->prunedBackups.front() == savedBackups.back(), "long path pruning reports original canonical backup path");
        savedBackups.push_back(saved.value->backup);
        Require(*Sha256File(source).value == saved.value->written.sha256, "long-backup save commits verified candidate");
        opened = MapArchiveSession::Open(source);
        RequireSuccess(opened, "reopen long-backup saved source");
    }
    Require(!std::filesystem::exists(api(savedBackups[0])) && !std::filesystem::exists(api(savedBackups[1]))
        && std::filesystem::exists(api(savedBackups[2])), "long backup retention removes only older owned objects");
    RequireNoSavingTemporary(directory.Path());
    std::error_code cleanupError;
    std::filesystem::remove_all(api(backups), cleanupError);
    Require(!cleanupError, "clean long backup fixture through extended absolute path");
}

void TestSaveInPlaceCleansRecoveryWhileOriginalReaderIsHeld() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto original = ReadBytes(source);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open held-reader in-place fixture");
    struct Reader {
        HANDLE handle;
        ~Reader() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    } reader{CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    Require(reader.handle != INVALID_HANDLE_VALUE, "hold original read handle with delete sharing");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("held-reader-new-script")}};
    const auto saved = opened.value->SaveInPlace(edits);
    RequireSuccess(saved, "save while original reader remains open");
    Require(ReadBytes(saved.value->backup) == original, "held-reader save retains byte-exact original backup");
    Require(*Sha256File(source).value == saved.value->written.sha256, "held-reader save commits verified new source");
    auto reopened = MapArchiveSession::Open(source);
    RequireSuccess(reopened, "reopen new source while old reader is held");
    Require(reopened.value->ReadMember("war3map.j").value == std::optional(Bytes("held-reader-new-script")), "new source contains requested member");
    std::vector<std::byte> heldBytes(original.size());
    LARGE_INTEGER start{};
    Require(SetFilePointerEx(reader.handle, start, nullptr, FILE_BEGIN) != 0, "seek held original reader after save");
    DWORD read = 0;
    Require(ReadFile(reader.handle, heldBytes.data(), static_cast<DWORD>(heldBytes.size()), &read, nullptr) != 0
        && read == heldBytes.size() && heldBytes == original, "existing reader still reads original bytes after save");
    for (const auto& diagnostic : saved.diagnostics) {
        if (diagnostic.code.starts_with("RECOVERY_")) std::cout << diagnostic.code << ": " << diagnostic.message << '\n';
    }
    RequireNoSavingTemporary(directory.Path()); // reader仍存活；恢复目录不能依赖外部reader先关闭。
}

void TestSaveInPlaceKeepsSourceWhenLocked() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto originalBytes = ReadBytes(source);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open locked fixture");
    // 模拟 World Editor 打开地图：允许读取，但不允许写入、删除或改名。
    const HANDLE lock = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(lock != INVALID_HANDLE_VALUE, "lock source");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("locked-script")}};
    const auto saved = opened.value->SaveInPlace(edits);
    const auto holders = IO::WhoHolds(source);
    CloseHandle(lock);
    Require(!saved.Succeeded(), "locked source cannot be replaced");
    // 占着它的就是这个测试程序，名字写得出来。
    Require(holders.held && holders.programs.size() == 1 && holders.Names().find("MapArchiveSession") != std::string::npos, "the program in the way has a name");
    Require(holders.Names().find("（") == std::string::npos, "a program named like its file is written once");
    Require(saved.diagnostics.front().message.find(holders.Names()) != std::string::npos, "the message names the program");
    Require(!IO::WhoHolds(source).held && !IO::WhoHolds(directory.Path() / L"nothing-there.w3x").held, "nobody is in the way any more");
    {
        const HANDLE polite = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Require(polite != INVALID_HANDLE_VALUE && !IO::WhoHolds(source).held && IO::WhoHolds(source).Names() == "别的程序", "a reader that lets others replace the file");
        CloseHandle(polite);
    }
    Require(std::any_of(saved.diagnostics.begin(), saved.diagnostics.end(),
        [](const Diagnostic& item) { return item.code == "REPLACE_FAILED"; }), "failure reported as replace failure");
    Require(ReadBytes(source) == originalBytes, "locked source bytes unchanged");
    Require(DirectoryFiles(directory.Path() / L"War3MapEditor Backups").empty(), "no backup left behind");
    Require(opened.value->VerifySourceUnchanged().Succeeded(), "session baseline still valid after failure");
    RequireNoSavingTemporary(directory.Path());
    // 解除占用后同一会话可以正常写回。
    RequireSuccess(opened.value->SaveInPlace(edits), "save after lock released");
}

// 可压缩的多扇区成员（原创合成文本）。
std::vector<std::byte> LargeMember() {
    std::string text;
    for (int line = 0; text.size() < 3 * Mpq::kMpqWriterSectorSize + 123; ++line) {
        text += "function Synthetic_" + std::to_string(line) + " takes nothing returns nothing\r\nendfunction\r\n";
    }
    return Bytes(text);
}

std::map<std::string, std::vector<std::byte>> MemberMap(const MapArchiveSession& session) {
    std::map<std::string, std::vector<std::byte>> result;
    for (const auto& member : session.Members()) result.emplace(member.name, member.data);
    return result;
}

// 未改动成员原样复用源块：候选中的原始块与源完全相同；改动成员重新压缩且内容正确。
void TestUnchangedMembersReuseSourceBlocks() {
    TempDirectory directory;
    auto members = Members();
    members.push_back({"war3map.w3u", LargeMember()});
    const auto source = directory.Path() / "large.w3x";
    RequireSuccess(WriteVerifiedArchive(source, members, Prefix()), "write large fixture");
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open large fixture");
    const std::vector<MemberReplacement> edits{{"war3map.j", LargeMember()}};
    const auto candidatePath = directory.Path() / "reused.w3x";
    RequireSuccess(opened.value->SaveCandidate(candidatePath, edits), "save reusing blocks");
    auto sourceArchive = Mpq::MpqArchive::OpenReadOnly(source);
    auto candidate = Mpq::MpqArchive::OpenReadOnly(candidatePath);
    RequireSuccess(sourceArchive, "open source archive");
    RequireSuccess(candidate, "open candidate archive");
    for (const auto& member : members) {
        if (member.name == "war3map.j") continue;
        const auto original = sourceArchive.value->ReadRawBlock(member.name);
        const auto copied = candidate.value->ReadRawBlock(member.name);
        RequireSuccess(original, "source raw block " + member.name);
        RequireSuccess(copied, "candidate raw block " + member.name);
        Require(original.value->bytes == copied.value->bytes && original.value->flags == copied.value->flags,
            "unchanged member keeps its original compressed block: " + member.name);
        Require(candidate.value->ReadFile(member.name).value == std::optional(member.data), "reused block decodes: " + member.name);
    }
    const auto large = sourceArchive.value->ReadRawBlock("war3map.w3u");
    Require(large.value->bytes.size() < LargeMember().size() && (large.value->flags & Mpq::kFileCompress) != 0,
        "fixture member is really compressed");
    Require(candidate.value->ReadFile("war3map.j").value == std::optional(LargeMember()), "edited member recompressed");
}

// 源归档扇区大小与默认不同（YDWE 保存的地图为 64 KB）：候选沿用源归档的扇区大小，未改动成员的原始块照样复用；
// 写出器拒绝把分扇区块写进扇区大小不同的归档。
void TestSourceSectorSizeIsKept() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    {
        // 前置头 1024 字节之后是 MPQ 头；0x0E 处的扇区位移由 3（4096）改为 4（8192）。
        // 夹具成员都小于一个扇区，改后仍是合法归档。
        std::fstream file(source, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(1024 + 0x0E);
        file.put(static_cast<char>(4));
    }
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open 8192-sector fixture");
    auto sourceArchive = Mpq::MpqArchive::OpenReadOnly(source);
    RequireSuccess(sourceArchive, "open 8192-sector archive");
    Require(sourceArchive.value->SectorSize() == 8192, "fixture sector size");
    const auto raw = sourceArchive.value->ReadRawBlock("war3map.j");
    RequireSuccess(raw, "raw block from 8192-sector archive");
    Require(raw.value->sectorSize == 8192, "raw block records its sector size");

    const auto candidatePath = directory.Path() / "resectored.w3x";
    RequireSuccess(opened.value->SaveCandidate(candidatePath, {}), "save keeping the source sector size");
    auto reopened = MapArchiveSession::Open(candidatePath);
    RequireSuccess(reopened, "reopen candidate");
    Require(MemberMap(*reopened.value) == MemberMap(*opened.value), "candidate keeps every member");
    const auto rewritten = Mpq::MpqArchive::OpenReadOnly(candidatePath);
    RequireSuccess(rewritten, "open candidate archive");
    Require(rewritten.value->SectorSize() == 8192, "candidate keeps the source sector size");
    const auto copied = rewritten.value->ReadRawBlock("war3map.j");
    RequireSuccess(copied, "candidate raw block");
    Require(copied.value->bytes == raw.value->bytes && copied.value->flags == raw.value->flags,
        "unchanged member reuses its 8192-sector block");

    // 默认扇区大小（4096）的归档不接受按 8192 切分的块。
    if ((raw.value->flags & Mpq::kFileSingleUnit) == 0 && raw.value->fileSize != 0) {
        const std::vector<Mpq::MpqBuildFile> files{{"war3map.j", {}, true, *raw.value}};
        const auto rejected = Mpq::WriteMpqArchive(directory.Path() / "mismatch.w3x", files);
        Require(!rejected.Succeeded() && rejected.diagnostics.front().code == "RAW_BLOCK_NOT_PORTABLE",
            "writer rejects a block split with another sector size");
    }
}

// 保存后由内存构造的会话与从磁盘重新打开的会话一致；新文件被改动时拒绝。
void TestAfterSaveMatchesReopenedSession() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "open after-save fixture");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("edited-script")}, {"war3map.w3t", Bytes("new-object")}};
    const std::vector<std::string> removals{"imports/empty.bin"};
    const auto candidatePath = directory.Path() / "after.w3x";
    const auto saved = opened.value->SaveCandidate(candidatePath, edits, removals);
    RequireSuccess(saved, "save for after-save");
    Require(saved.value->fileSize == std::filesystem::file_size(candidatePath), "receipt records file size");
    auto rebased = opened.value->AfterSave(*saved.value, edits, removals);
    auto reopened = MapArchiveSession::Open(candidatePath);
    RequireSuccess(rebased, "rebase in memory");
    RequireSuccess(reopened, "reopen from disk");
    Require(MemberMap(*rebased.value) == MemberMap(*reopened.value), "same members and bytes");
    Require(rebased.value->ReadMember("(listfile)").value == reopened.value->ReadMember("(listfile)").value, "same listfile");
    Require(std::ranges::equal(rebased.value->Prefix(), reopened.value->Prefix()), "same prefix");
    Require(rebased.value->SourceSha256() == reopened.value->SourceSha256(), "same hash");
    Require(rebased.value->SourcePath() == reopened.value->SourcePath(), "same path");
    Require(rebased.value->VerifySourceUnchanged().Succeeded(), "rebased session verifies against the file");
    Require(rebased.value->SaveCandidate(directory.Path() / "chained.w3x", {}).Succeeded(), "rebased session saves again");

    auto forgedReceipt = *saved.value;
    forgedReceipt.sha256[0] = forgedReceipt.sha256[0] == '0' ? '1' : '0';
    const auto forged = opened.value->AfterSave(forgedReceipt, edits, removals);
    Require(!forged.Succeeded() && !forged.value && forged.diagnostics.front().code == "SAVED_FILE_CHANGED",
        "receipt with incorrect SHA cannot rebase");

    // 前置数据可改而不影响归档成员和长度；此时旧收据仍必须拒绝重设基线。
    {
        std::fstream file(candidatePath, std::ios::binary | std::ios::in | std::ios::out);
        Require(file.good(), "open saved candidate for same-size tamper");
        file.seekp(128);
        file.put(static_cast<char>(0xC5));
        Require(file.good(), "write same-size prefix tamper");
    }
    Require(std::filesystem::file_size(candidatePath) == saved.value->fileSize, "tampered file keeps receipt size");
    auto structurallyValid = MapArchiveSession::Open(candidatePath);
    RequireSuccess(structurallyValid, "same-size tamper keeps archive readable");
    Require(MemberMap(*structurallyValid.value) == MemberMap(*reopened.value), "same-size tamper keeps member inventory");
    const auto oldBaseline = opened.value->SourceSha256();
    const auto tampered = opened.value->AfterSave(*saved.value, edits, removals);
    Require(!tampered.Succeeded() && !tampered.value && tampered.diagnostics.front().code == "SAVED_FILE_CHANGED",
        "same-size changed result cannot rebase");
    Require(opened.value->SourceSha256() == oldBaseline && opened.value->VerifySourceUnchanged().Succeeded(),
        "failed rebase leaves original session baseline intact");

    // 原地保存后同样可以直接切换。
    auto inPlace = opened.value->SaveInPlace(edits, removals, {directory.Path() / "backups", 0});
    RequireSuccess(inPlace, "save in place for after-save");
    auto rebasedInPlace = opened.value->AfterSave(inPlace.value->written, edits, removals);
    RequireSuccess(rebasedInPlace, "rebase after in-place save");
    Require(rebasedInPlace.value->VerifySourceUnchanged().Succeeded(), "in-place rebase verifies");

    { std::ofstream file(candidatePath, std::ios::binary | std::ios::app); file.put('x'); }
    const auto changed = opened.value->AfterSave(*saved.value, edits, removals);
    Require(!changed.Succeeded() && changed.diagnostics.front().code == "SAVED_FILE_CHANGED", "changed result is refused");
}

void TestOpenObserverCannotChangeQualification() {
    TempDirectory scratch;
    const auto path = scratch.Path() / "observer.mpq";
    const std::vector<MapArchiveMember> members{{"fixture.bin", Bytes("original bounded payload")}};
    Require(WriteVerifiedArchive(path, members).Succeeded(), "write observer fixture");
    const auto plain = MapArchiveSession::Open(path); RequireSuccess(plain, "plain observer fixture");
    std::vector<std::string> events;
    const auto observed = MapArchiveSession::Open(path, nullptr, [&](std::string_view event) { events.emplace_back(event); });
    RequireSuccess(observed, "observed fixture");
    // 末尾核对报告来源证明方式：R租约从散列前一直稳定时复用散列，否则完整重读；两种都合法，但必须报告其一。
    Require(events.size() == 9 && (events[7] == "open-snapshot-proof-reused" || events[7] == "open-snapshot-proof-full-read"),
        "final verify reports how the source proof was obtained");
    events.erase(events.begin() + 7);
    Require(events == std::vector<std::string>{"begin/open-snapshot-source-sha", "end/open-snapshot-source-sha",
        "begin/open-snapshot-inventory", "end/open-snapshot-inventory", "begin/open-snapshot-decode-members",
        "end/open-snapshot-decode-members", "begin/open-snapshot-final-verify", "end/open-snapshot-final-verify"},
        "observed phases are balanced and ordered");
    Require(plain.value->SourceSha256() == observed.value->SourceSha256()
        && observed.value->ReadMember("fixture.bin").value == std::optional{Bytes("original bounded payload")},
        "observer preserves actual identity and decoded bytes");
    const auto throwing = MapArchiveSession::Open(path, nullptr, [](std::string_view) { throw std::runtime_error("observer"); });
    RequireSuccess(throwing, "throwing observer does not alter intake");
}
void TestMinimapSnapshotIsBoundedAndCancellable() {
    TempDirectory scratch;
    const auto path = scratch.Path() / "minimap.mpq";
    // 原创无害夹具；观察器断言该成员从未进入小地图复制分发。
    const std::vector<MapArchiveMember> members{
        {"x.ai", Bytes("fixture only")}, {"war3map.w3e", Bytes("terrain fixture")},
        {"unrelated.bin", Bytes("not a minimap input")}};
    Require(WriteVerifiedArchive(path, members).Succeeded(), "write minimap snapshot fixture");
    auto source = MapArchiveSession::Open(path);
    RequireSuccess(source, "open minimap snapshot fixture");
    std::vector<std::string> observed;
    auto frozen = source.value->FreezeMinimapSnapshot(nullptr,
        [&](std::string_view name) { observed.emplace_back(name); });
    RequireSuccess(frozen, "freeze minimap source");
    Require(observed == std::vector<std::string>{"minimap-snapshot-copy/war3map.w3e"},
        "minimap snapshot never dispatches unrelated or guide members");
    Require(frozen.value->Members().size() == 1
        && frozen.value->Members()[0].data == Bytes("terrain fixture")
        && frozen.value->SourceSha256() == source.value->SourceSha256(), "snapshot owns bounded input and source identity");
    Require(frozen.value->PinSourceForExactCaptures().Succeeded(), "snapshot can hold its own source lease");
    ProjectSaveControl cancelled;
    Require(cancelled.RequestCancellation(), "cancel minimap work");
    const auto copy = source.value->FreezeMinimapSnapshot(&cancelled);
    Require(!copy.Succeeded() && copy.diagnostics.front().code == kProjectSaveCancelledCode,
        "cancelled minimap copy stops before dispatch");
    auto other = source.value->FreezeMinimapSnapshot();
    RequireSuccess(other, "second independent snapshot");
    const auto pinned = other.value->PinSourceForExactCaptures(&cancelled);
    Require(!pinned.Succeeded() && pinned.diagnostics.front().code == kProjectSaveCancelledCode,
        "source hash can be cancelled without qualifying a lease");
}
} // namespace

// 官方地图文件尾的强签名块（"NGIS" + 256 字节，合成字节，只表示结构形态）：会话可编辑，
// 另存、追加保存与原地保存的结果都不带它；多一个字节的尾巴仍拒绝。
void AppendTrailer(const std::filesystem::path& path, std::string_view magic, std::size_t extra) {
    std::ofstream file(path, std::ios::binary | std::ios::app);
    file.write(magic.data(), static_cast<std::streamsize>(magic.size()));
    const std::string signature(extra, '\x5a');
    file.write(signature.data(), static_cast<std::streamsize>(signature.size()));
    Require(bool(file), "append synthetic trailer");
}

void RequireNoTrailer(const std::filesystem::path& path, const std::string& context) {
    auto archive = Mpq::MpqArchive::OpenReadOnly(path);
    RequireSuccess(archive, context + ": reopen");
    Require(archive.value->StrongSignatureSize() == 0 && std::filesystem::file_size(path)
        == archive.value->ArchivePrefixSize() + archive.value->DeclaredArchiveSize(), context + ": no bytes after the archive");
}

void TestStrongSignatureIsDroppedOnSave() {
    TempDirectory directory;
    const auto source = CreateSource(directory);
    const auto unsignedBytes = ReadBytes(source);
    AppendTrailer(source, "NGIS", 256);
    auto opened = MapArchiveSession::Open(source);
    RequireSuccess(opened, "signed source opens as an editable snapshot");
    Require(opened.value->SourceHasStrongSignature(), "session reports the strong signature");
    const std::vector<MemberReplacement> edits{{"war3map.j", Bytes("signed-edit")}};
    const auto candidatePath = directory.Path() / "signed-candidate.w3x";
    const auto saved = opened.value->SaveCandidate(candidatePath, edits);
    RequireSuccess(saved, "save as from a signed source");
    RequireNoTrailer(candidatePath, "save as");
    auto reopened = MapArchiveSession::Open(candidatePath);
    RequireSuccess(reopened, "reopen signed save as");
    Require(!reopened.value->SourceHasStrongSignature(), "saved map is unsigned");
    Require(reopened.value->ReadMember("war3map.j").value == std::optional(Bytes("signed-edit")), "edit written");
    for (const auto& member : Members()) {
        if (member.name == "war3map.j") continue;
        Require(reopened.value->ReadMember(member.name).value == std::optional(member.data), "untouched member preserved");
    }
    auto rebased = opened.value->AfterSave(*saved.value, edits);
    RequireSuccess(rebased, "rebase onto the unsigned save");
    Require(!rebased.value->SourceHasStrongSignature(), "rebased session follows the saved file");

    // 原地保存：备份保留带签名的原字节，写回的地图不带签名。
    const auto signedBytes = ReadBytes(source);
    const auto inPlace = opened.value->SaveInPlace(edits);
    RequireSuccess(inPlace, "save a signed source in place");
    Require(ReadBytes(inPlace.value->backup) == signedBytes, "backup keeps the signed original");
    RequireNoTrailer(source, "in place");
    RequireNoSavingTemporary(directory.Path());

    // 有文件认不出名字的图：签名一样不写回，那个文件一个字节不变。
    const auto opaque = CreateOpaqueSource(directory);
    AppendTrailer(opaque, "NGIS", 256);
    auto opaqueSession = MapArchiveSession::Open(opaque);
    RequireSuccess(opaqueSession, "signed opaque source opens");
    Require(opaqueSession.value->HasOpaqueMembers() && opaqueSession.value->SourceHasStrongSignature(), "opaque and signed");
    const auto opaqueTarget = directory.Path() / "signed-opaque-candidate.w3x";
    const std::vector<MemberReplacement> opaqueEdits{{"KNOWN.BIN", Bytes("signed-known")}};
    RequireSuccess(opaqueSession.value->SaveCandidate(opaqueTarget, opaqueEdits), "append save of a signed opaque source");
    RequireNoTrailer(opaqueTarget, "append save");
    Require(RawBytes(opaqueTarget, "opaque.bin") == RawBytes(opaque, "opaque.bin"), "not a byte of the nameless file changed");
    auto opaqueArchive = Mpq::MpqArchive::OpenReadOnly(opaqueTarget);
    RequireSuccess(opaqueArchive, "reopen signed opaque candidate");
    Require(opaqueArchive.value->ReadFile("opaque.bin").value == std::optional(Bytes("secret-raw-12345")),
        "anonymous member still readable");

    // 只认恰好一个签名块。
    const auto longer = directory.Path() / "signed-plus-one.w3x";
    {
        std::ofstream file(longer, std::ios::binary);
        file.write(reinterpret_cast<const char*>(unsignedBytes.data()), static_cast<std::streamsize>(unsignedBytes.size()));
    }
    AppendTrailer(longer, "NGIS", 257);
    Require(!MapArchiveSession::Open(longer).Succeeded(), "a signature block plus one byte is still rejected");
}

int main() {
    try {
        TestCompleteRoundTripAndIndependentBaseline();
        TestMinimapSnapshotIsBoundedAndCancellable();
        TestOpenObserverCannotChangeQualification();
        TestRejectedChangesLeaveSessionAndFilesUntouched();
        TestWholeLargeScriptCanBeCaptured();
        TestTerrainReadSourceIsScopedAndCannotSave();
        TestReadProofOutlivesItsRequestingThread();
        TestCopiesShareMemberBytes();
        TestExactReadIsRememberedForItsBaseline();
        TestUnwrittenSourceIsReadInFullOnce();
        TestMappedWritesAreNotTrusted();
        TestExternalSourceChangeAndReplacement();
        TestIncompleteListAndTrailingData();
        TestStrongSignatureIsDroppedOnSave();
        TestNamelessFilesSurviveASave();
        TestRepeatedOpaqueSavesDoNotGrow();
        TestFilesComeAndGoBesideNamelessOnes();
        TestChineseNamesAreNames();
        TestNamesStoredByTheWorldEditor();
        TestUnusableListedNamesAreKeptAsTheyAre();
        TestStaleChecksumsAreCleared();
        TestExactMemberCaptureDistinguishesOpaqueMissingAndEmpty();
        TestExactCaptureLeaseIsOwnedAndKeepsRealReadback();
        TestPinnedAtomicReplaceKeepsIdentityAndVerifiedBackup();
        TestExactCaptureLeaseDoesNotTrustWritableMappings();
        TestSavedCaptureLeaseDoesNotTrustWritableMappings();
        TestOpenCanKeepSourceProofForCatalogCapture();
        TestParallelDecodeKeepsEveryMemberExact();
        TestReservedPlatformByteAndMetadataMembers();
        TestProjectWriterAndInvalidPrefix();
        TestSaveInPlaceReplacesSourceAndKeepsBackup();
        TestSaveInPlaceRejectsExternallyChangedSource();
        TestSaveInPlacePrunesOnlyOwnBackups();
        TestSaveInPlaceSeparatesSameNamedSourcesAndSupportsUnlimitedRetention();
        TestSaveInPlacePreservesChangedBackupsAndInvalidOwnership();
        TestSaveInPlaceRejectsBackupFilePathBeforeSourceChange();
        TestSaveInPlaceCrossVolumeBackup();
        TestSaveInPlaceWithLongBackupOwnershipPaths();
        TestSaveInPlaceCleansRecoveryWhileOriginalReaderIsHeld();
        TestSaveInPlaceKeepsSourceWhenLocked();
        TestUnchangedMembersReuseSourceBlocks();
        TestSourceSectorSizeIsKept();
        TestAfterSaveMatchesReopenedSession();
        std::cout << "MapArchiveSession: all scenarios passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
