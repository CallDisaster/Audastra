#include "WorldTerrainAssets.h"
#include "WorldPathingHelperPresenter.h"
#include "WorldThumbnailCache.h"
#include "EditorProject.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/MapData/NativeEditorProfileInputs.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QUndoStack>

#include <algorithm>
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace War3Map;
using namespace War3Map::Modules;
namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Require(bool value, const std::string& message) { Require(value, message.c_str()); }
std::string PathText(const std::filesystem::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}
std::shared_ptr<const std::vector<std::byte>> Payload(std::string_view text) {
    std::vector<std::byte> bytes;
    for (const unsigned char value : text) bytes.push_back(static_cast<std::byte>(value));
    return std::make_shared<const std::vector<std::byte>>(std::move(bytes));
}
void BindProject(QtProject::EditorProject& project, const WorldTerrainSources& sources) {
    auto opened = MapArchiveSession::Open(sources.archivePath); Require(opened.Succeeded(), "open project archive fixture");
    project.sourceArchivePath_ = sources.archivePath;
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*opened.value));
}
WorldTerrainSources Capture(const QtProject::EditorProject& project) {
    auto captured = CaptureWorldTerrainSources(project); Require(captured.Succeeded(), "capture complete world sources");
    return std::move(*captured.value);
}
template<class Sources>
auto& Entry(Sources& sources, std::string_view path) {
    const auto found = std::find_if(sources.entries.begin(), sources.entries.end(),
        [&](const auto& entry) { return entry.path == path; });
    Require(found != sources.entries.end(), "captured resource entry exists"); return *found;
}
void Import(QtProject::EditorProject& project, QString path, std::shared_ptr<const std::vector<std::byte>> bytes) {
    std::vector<QtProject::EditorProject::ImportPayload> payloads{{std::move(path), std::move(bytes)}};
    Require(project.AddImportPayloads(payloads, true, QStringLiteral("owned fixture import")).isEmpty(), "publish actual import transaction");
}
std::string HelperIdentity(const WorldTerrainSources& sources) {
    auto identity = WorldPathingHelperResourceIdentity(sources, 7); Require(identity.Succeeded(), "helper source identity");
    return std::move(*identity.value);
}
QString ThumbnailIdentity(WorldThumbnailCache& cache, const WorldTerrainSources& sources) {
    cache.SetContext({QStringLiteral("fixture"), 1, 0}, Result<WorldTerrainSources>::Success(sources), [] { return true; });
    Render::ModelInstanceRequest request; request.modelPath = "Fixture.bin";
    return cache.Request(std::move(request)); // 空backend只比较生产请求键，不生成图像或请求GPU。
}
WorldTerrainSources Fixture(const std::filesystem::path& path) {
    const std::vector<Mpq::MpqBuildFile> files{{"Fixture.bin", {std::byte{1}, std::byte{2}, std::byte{3}}}};
    Require(Mpq::WriteMpqArchive(path, files).Succeeded(), "write original fixture archive");
    const auto digest = Sha256File(path); Require(digest.Succeeded(), "hash fixture");
    WorldTerrainSources sources; sources.archivePath = path; sources.archiveSha = *digest.value;
    sources.entries.push_back({"Fixture.bin", "Fixture.bin", {}});
    return sources;
}
void VerifiedLeaseSkipsHashWithoutSharingTheReader() {
    QTemporaryDir directory; Require(directory.isValid(), "temporary directory");
    const auto sources = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    WorldResourceReader::OpenTimings cold, warm;
    auto first = WorldResourceReader::Open(sources, nullptr, &cold);
    Require(first.Succeeded() && !cold.verifiedArchiveReused && cold.hashedBytes == std::filesystem::file_size(sources.archivePath),
        "first lease performs complete SHA");
    auto second = WorldResourceReader::Open(sources, first.value->get(), &warm);
    Require(second.Succeeded() && warm.verifiedArchiveReused && warm.hashedBytes == 0 && warm.hashNs == 0,
        "same locked file reuses only verified SHA capability");
    const auto writer = CreateFileW(sources.archivePath.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto error = GetLastError();
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    Require(writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION, "live source lease denies in-place writes");
    first.value->reset();
    const auto read = (*second.value)->ReadAnimationResource("Fixture.bin", 1024);
    Require(read.Succeeded() && read.value->bytes == std::vector<std::byte>{std::byte{1}, std::byte{2}, std::byte{3}}
        && (*second.value)->VerifyCurrentSource().Succeeded(), "new reader owns independent lease and MPQ");
    auto wrongHash = sources; wrongHash.archiveSha.assign(64, '0');
    const auto refused = WorldResourceReader::Open(wrongHash, second.value->get());
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "caller supplied expected SHA remains mandatory");
}
// 不传已校验读取器也只散列一次：只要还有一份已校验租约指着同一文件；全部释放后照常完整校验。
void LiveVerifiedLeaseIsSharedAcrossIndependentOpens() {
    QTemporaryDir directory; Require(directory.isValid(), "temporary directory");
    const auto sources = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"shared.w3x");
    WorldResourceReader::OpenTimings timing;
    auto first = WorldResourceReader::Open(sources, nullptr, &timing);
    Require(first.Succeeded() && timing.hashedBytes != 0, "the first open performs the complete SHA");
    auto second = WorldResourceReader::Open(sources, nullptr, &timing);
    Require(second.Succeeded() && timing.verifiedArchiveReused && timing.hashedBytes == 0, "an independent open shares the live proof");
    first.value->reset();
    auto third = WorldResourceReader::Open(sources, nullptr, &timing);
    Require(third.Succeeded() && timing.verifiedArchiveReused, "the proof passes on while any verified lease is alive");
    const auto copy = sources.archivePath.parent_path() / L"copy.w3x";
    std::filesystem::copy_file(sources.archivePath, copy);
    auto other = sources; other.archivePath = copy;
    const auto foreign = WorldResourceReader::Open(other, nullptr, &timing);
    Require(foreign.Succeeded() && !timing.verifiedArchiveReused && timing.hashedBytes != 0, "identical bytes in another file are hashed again");
    auto wrong = sources; wrong.archiveSha.assign(64, '0');
    const auto refused = WorldResourceReader::Open(wrong);
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED", "a different expected SHA is still checked");
    second.value->reset(); third.value->reset();
    const auto fresh = WorldResourceReader::Open(sources, nullptr, &timing);
    Require(fresh.Succeeded() && !timing.verifiedArchiveReused && timing.hashedBytes != 0, "no live lease means a complete SHA again");
}
void ReplacementWithIdenticalBytesDoesNotReuseOldIdentity() {
    QTemporaryDir directory; Require(directory.isValid(), "temporary directory");
    const auto sources = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    auto original = WorldResourceReader::Open(sources); Require(original.Succeeded(), "open first source");
    // 逐帧核对：首次完整核对并建立目录通知，紧接着的一次沿用结论。
    Require((*original.value)->VerifyCurrentSourceForFrame().Succeeded() && (*original.value)->VerifyCurrentSourceForFrame().Succeeded(),
        "per-frame source check passes on the unchanged source");
    auto replacement = sources; replacement.archivePath = sources.archivePath.parent_path() / L"replacement.w3x";
    std::filesystem::copy_file(sources.archivePath, replacement.archivePath);
    const auto identicalHash = Sha256File(replacement.archivePath);
    Require(identicalHash.Succeeded() && *identicalHash.value == sources.archiveSha, "replacement is byte identical");
    const auto foreign = WorldResourceReader::Open(replacement, original.value->get());
    Require(!foreign.Succeeded() && foreign.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "same digest and bytes on another file are not the held lease");
    if (MoveFileExW(replacement.archivePath.c_str(), sources.archivePath.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
        const auto replaceError = GetLastError();
        std::cerr << "MoveFileEx(REPLACE_EXISTING) under deny-write lease failed: " << replaceError
            << "; retaining original in a sibling test path before replacing source path\n";
        // 某些Windows文件系统不允许覆盖一个仍被拒写租约占用的目标，但允许共享DELETE
        // 的原文件改名。保留原文件与其句柄，再安装相同字节的新文件，仍必须证明确实拒旧身份。
        const auto retained = sources.archivePath.parent_path() / L"retained-original.w3x";
        const auto movedOriginal = MoveFileExW(sources.archivePath.c_str(), retained.c_str(), 0);
        if (!movedOriginal) std::cerr << "MoveFileEx(retain original) failed: " << GetLastError() << '\n';
        Require(movedOriginal != FALSE, "test-only original rename under delete-sharing lease");
        const auto movedReplacement = MoveFileExW(replacement.archivePath.c_str(), sources.archivePath.c_str(), 0);
        if (!movedReplacement) std::cerr << "MoveFileEx(install replacement) failed: " << GetLastError() << '\n';
        Require(movedReplacement != FALSE, "test-only new source installation after retaining original");
    }
    const auto current = (*original.value)->VerifyCurrentSource();
    Require(!current.Succeeded() && current.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "current path replacement is detected");
    // 逐帧核对由目录变化通知触发完整核对，最迟满 1 秒也会完整核对；替换必须在这个界限内报出。
    const auto replacedAt = std::chrono::steady_clock::now();
    auto frameCheck = (*original.value)->VerifyCurrentSourceForFrame();
    while (frameCheck.Succeeded() && std::chrono::steady_clock::now() - replacedAt < std::chrono::milliseconds(1500)) {
        Sleep(20); frameCheck = (*original.value)->VerifyCurrentSourceForFrame();
    }
    Require(!frameCheck.Succeeded() && frameCheck.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "per-frame source check reports the replaced source within its one-second bound");
    std::cout << "frame_source_check_detect_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - replacedAt).count() << '\n';
    const auto stale = WorldResourceReader::Open(sources, original.value->get());
    Require(!stale.Succeeded() && stale.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "replaced path cannot inherit old verification");
    WorldResourceReader::OpenTimings freshTiming;
    const auto fresh = WorldResourceReader::Open(sources, nullptr, &freshTiming);
    Require(fresh.Succeeded() && freshTiming.hashedBytes != 0 && !freshTiming.verifiedArchiveReused,
        "explicit fresh open validates replacement independently");
}

void OwnedImportsWinAndKeepAnimationProvenance() {
    QTemporaryDir directory; Require(directory.isValid(), "owned import temporary directory");
    const auto fixture = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    QtProject::EditorProject project; BindProject(project, fixture);
    project.war3GameRoot_ = fixture.archivePath.parent_path() / L"game";
    std::filesystem::create_directory(project.war3GameRoot_);
    const std::vector<Mpq::MpqBuildFile> gameFiles{{"Fixture.bin", {std::byte{9}}},
        {"New.bin", {std::byte{8}}}, {"GameOnly.bin", {std::byte{7}}}};
    Require(Mpq::WriteMpqArchive(project.war3GameRoot_ / L"War3.mpq", gameFiles).Succeeded(), "write competing game fixture");
    const auto replacement = Payload("owned map replacement"), added = Payload("owned new import");
    Import(project, QStringLiteral("Fixture.bin"), replacement);
    Import(project, QStringLiteral("New.bin"), added);
    const auto sources = Capture(project), repeated = Capture(project);
    const auto& replaced = Entry(sources, "Fixture.bin"); const auto& created = Entry(sources, "New.bin");
    // 导入时工程复制一份正文（调用方可能还握着可变别名）；抓取时共用工程那一份，不再复制。
    const auto projectOwner = [&](QStringView path) {
        const auto imports = project.CaptureAssets().imports;
        const auto found = std::find_if(imports.begin(), imports.end(), [&](const auto& row) { return row.archivePath == path; });
        Require(found != imports.end(), "project keeps the pending import");
        Require(*found->ownedPayload == *(path == u"New.bin" ? added : replacement), "project import keeps the imported bytes");
        return found->ownedPayload;
    };
    Require(replaced.ownedPayload == projectOwner(u"Fixture.bin"), "capture preserves owned replacement owner; actual owner_equal="
        + std::to_string(replaced.ownedPayload == projectOwner(u"Fixture.bin")));
    Require(replaced.archivePath == "Fixture.bin", "capture preserves owned replacement archive path; actual='"
        + replaced.archivePath + "', expected='Fixture.bin'");
    Require(replaced.diskPath.empty(), "capture preserves owned replacement without disk path; actual='"
        + replaced.diskPath.generic_string() + "'");
    Require(replaced.size == static_cast<std::int64_t>(replacement->size()), "capture preserves owned replacement size; actual="
        + std::to_string(replaced.size) + ", expected=" + std::to_string(replacement->size()));
    Require(!replaced.ambiguous, "capture preserves unambiguous owned replacement; actual ambiguous="
        + std::to_string(replaced.ambiguous));
    Require(replaced.ownedPayloadVersion != 0, "capture assigns a controlled owned version; actual version="
        + std::to_string(replaced.ownedPayloadVersion));
    Require(created.ownedPayload == projectOwner(u"New.bin") && created.archivePath.empty() && created.diskPath.empty(), "new import has no old archive or disk path");
    Require(SameWorldTerrainSources(sources, repeated), "same live immutable owners reuse captured versions");
    auto opened = WorldResourceReader::Open(sources); Require(opened.Succeeded(), "open owned resources");
    for (const auto& [path, expected] : std::vector<std::pair<std::string, std::shared_ptr<const std::vector<std::byte>>>>{
        {"Fixture.bin", replacement}, {"New.bin", added}}) {
        const auto read = (*opened.value)->Resolver().Read(path);
        Require(read.Succeeded() && read.value->bytes == *expected && read.value->location.layer == Resources::ResourceLayer::MapImport,
            "owned import wins over old map and same-name game resource");
        const auto& winner = read.value->location.readProvenance;
        Require(winner && winner->origin == Resources::ResourceReadOrigin::SessionOwned
            && winner->containerIdentity == "owned-version:" + std::to_string(Entry(sources, path).ownedPayloadVersion)
            && winner->memberPath == read.value->location.sourcePath && winner->sourceContext == sources.archiveSha,
            "static owned read records its controlled version and map context rather than the old archive member");
    }
    const auto fallback = (*opened.value)->Resolver().Read("GameOnly.bin");
    Require(fallback.Succeeded() && fallback.value->bytes == gameFiles[2].data, "uncovered game resource remains available");
    const auto animation = (*opened.value)->ReadAnimationResource("New.bin", added->size());
    const auto digest = Sha256(*added); Require(digest.Succeeded(), "owned animation expected digest");
    Require(animation.Succeeded() && animation.value->bytes == *added && animation.value->digest == *digest.value
        && animation.value->sourceLayer.ends_with("|session:owned"), "animation records actual bytes SHA and session-owned layer");
    const auto tooSmall = (*opened.value)->ReadAnimationResource("New.bin", added->size() - 1);
    Require(!tooSmall.Succeeded() && tooSmall.diagnostics.front().code == "WORLD_ANIMATION_RESOURCE_BUDGET",
        "owned animation obeys caller byte limit before copying");
    const auto metadataLimit = CaptureWorldTerrainSources(project, 1);
    Require(!metadataLimit.Succeeded() && metadataLimit.diagnostics.front().code == "WORLD_ASSET_METADATA_BUDGET", "metadata capture remains fail-closed");
    // 同名归档+会话覆盖的顺序不影响结果；两份会话正文仍属同层冲突。
    auto layered = sources; layered.entries.push_back({"FIXTURE.BIN", "Fixture.bin", {}, 3});
    auto layerReader = WorldResourceReader::Open(layered); Require(layerReader.Succeeded(), "owned import wins when archive entry follows");
    std::reverse(layered.entries.begin(), layered.entries.end());
    layerReader = WorldResourceReader::Open(layered); Require(layerReader.Succeeded(), "owned import wins when archive entry precedes");
    const auto layerRead = (*layerReader.value)->Resolver().Read("Fixture.bin");
    Require(layerRead.Succeeded() && layerRead.value->bytes == *replacement, "duplicate lower layer cannot replace owned bytes");
    layered.entries.push_back(replaced);
    const auto conflict = WorldResourceReader::Open(layered);
    Require(!conflict.Succeeded() && conflict.diagnostics.front().code == "WORLD_ASSET_CONFLICT", "same-layer owned duplicates are rejected");
}

void EmptyOwnedOverridesAndPerResourceBudgetsRemainLocal() {
    QTemporaryDir directory; Require(directory.isValid(), "resource budget temporary directory");
    const auto fixture = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    QtProject::EditorProject project; BindProject(project, fixture);
    Import(project, QStringLiteral("Fixture.bin"), Payload(""));
    auto empty = Capture(project);
    // 若错误地优先磁盘或给owned正文装disk guard，此不存在路径会使实际读取失败。
    Entry(empty, "Fixture.bin").diskPath = fixture.archivePath.parent_path() / L"missing-import.bin";
    auto opened = WorldResourceReader::Open(empty); Require(opened.Succeeded(), "open explicit empty owned override");
    const auto read = (*opened.value)->Resolver().Read("Fixture.bin");
    const auto animation = (*opened.value)->ReadAnimationResource("Fixture.bin", 0);
    const auto emptyDigest = Sha256({}); Require(emptyDigest.Succeeded(), "hash empty fixture");
    Require(read.Succeeded() && read.value->bytes.empty() && animation.Succeeded() && animation.value->bytes.empty()
        && animation.value->digest == *emptyDigest.value && animation.value->sourceLayer.ends_with("|session:owned"),
        "empty owned bytes override archive and invalid disk without fallback");
    Require(read.value->location.readProvenance
        && read.value->location.readProvenance->origin == Resources::ResourceReadOrigin::SessionOwned,
        "real empty owned content still has an actual read winner");
    project.pendingImports_.clear(); project.AssetUndoStack()->clear();
    const auto large = std::make_shared<const std::vector<std::byte>>(50 * 1024 * 1024, std::byte{4});
    project.pendingImports_.push_back({QStringLiteral("UnusedSound.wav"), {}, static_cast<qint64>(large->size()), large});
    auto sources = Capture(project);
    opened = WorldResourceReader::Open(sources); Require(opened.Succeeded(), "unused large owned sound does not block world reader");
    const auto ground = (*opened.value)->Resolver().Read("Fixture.bin");
    Require(ground.Succeeded() && ground.value->bytes.size() == 3, "unrelated original world member remains readable");
    const auto oversized = (*opened.value)->Resolver().Read("UnusedSound.wav");
    Require(!oversized.Succeeded() && oversized.diagnostics.front().code == "RESOURCE_READ_FAILED"
        && std::any_of(oversized.diagnostics.begin(), oversized.diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.code == "WORLD_ASSET_READ"; }), "actual owned read retains existing 16 MiB cap and resolver diagnostic wrapper");
    const auto animationOversized = (*opened.value)->ReadAnimationResource("UnusedSound.wav", large->size());
    Require(!animationOversized.Succeeded() && animationOversized.diagnostics.front().code == "WORLD_ANIMATION_RESOURCE_BUDGET", "animation cannot expand existing member cap");
    const auto boundary = std::make_shared<const std::vector<std::byte>>(16 * 1024 * 1024, std::byte{5});
    project.pendingImports_ = {{QStringLiteral("Boundary.bin"), {}, static_cast<qint64>(boundary->size()), boundary}};
    sources = Capture(project); opened = WorldResourceReader::Open(sources); Require(opened.Succeeded(), "open exact limit owned member");
    const auto boundaryRead = (*opened.value)->Resolver().Read("Boundary.bin");
    Require(boundaryRead.Succeeded() && boundaryRead.value->bytes == *boundary, "existing exact 16 MiB ability is preserved");
    auto ambiguous = sources; ambiguous.entries.front().ambiguous = true;
    Require(!SameWorldTerrainSources(sources, ambiguous), "ambiguity affects live source identity");
    const auto refused = WorldResourceReader::Open(ambiguous);
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "WORLD_ASSET_CONFLICT", "explicit ambiguous source fails before fallback");
    auto wrongSize = sources; ++Entry(wrongSize, "Boundary.bin").size;
    const auto sizeRefused = WorldResourceReader::Open(wrongSize);
    Require(!sizeRefused.Succeeded() && sizeRefused.diagnostics.front().code == "WORLD_ASSET_SIZE", "owned metadata must match actual bytes");
    project.pendingImports_.push_back(project.pendingImports_.front());
    const auto actualAmbiguous = Capture(project);
    Require(Entry(actualAmbiguous, "Boundary.bin").ambiguous, "capture preserves ambiguity from real AssetEntries");
    const auto ambiguityRefused = WorldResourceReader::Open(actualAmbiguous);
    Require(!ambiguityRefused.Succeeded() && ambiguityRefused.diagnostics.front().code == "WORLD_ASSET_CONFLICT",
        "actual duplicate imports cannot silently pick one payload");
}

void ReplacementUndoRedoAndBranchesInvalidateLongLivedKeys() {
    QTemporaryDir directory; Require(directory.isValid(), "cache identity temporary directory");
    const auto fixture = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    QtProject::EditorProject project; BindProject(project, fixture);
    WorldThumbnailCache thumbnails(nullptr);
    Import(project, QStringLiteral("Fixture.bin"), Payload("AAA"));
    const auto first = Capture(project); auto oldReader = WorldResourceReader::Open(first);
    Require(oldReader.Succeeded(), "open first owned snapshot");
    const auto helperFirst = HelperIdentity(first); const auto thumbFirst = ThumbnailIdentity(thumbnails, first);
    Import(project, QStringLiteral("Fixture.bin"), Payload("BBB"));
    const auto replacement = Capture(project);
    Require(!project.editTrackingReady_,
        "fixture deliberately covers imports before edit tracking is ready");
    Require(!SameWorldTerrainSources(first, replacement) && !(*oldReader.value)->MatchesSources(replacement), "equal-length owned replacement changes complete source identity");
    Require(HelperIdentity(replacement) != helperFirst && ThumbnailIdentity(thumbnails, replacement) != thumbFirst, "both long-lived keys observe owned replacement");
    const auto oldRead = (*oldReader.value)->Resolver().Read("Fixture.bin");
    auto newReader = WorldResourceReader::Open(replacement); Require(newReader.Succeeded(), "open replacement owned snapshot");
    const auto newRead = (*newReader.value)->Resolver().Read("Fixture.bin");
    Require(oldRead.Succeeded() && oldRead.value->bytes == *Payload("AAA") && newRead.Succeeded() && newRead.value->bytes == *Payload("BBB"), "old snapshot keeps original immutable bytes alive while new reader sees replacement");
    project.AssetUndoStack()->undo(); const auto undone = Capture(project);
    Require(SameWorldTerrainSources(first, undone) && !SameWorldTerrainSources(replacement, undone), "undo restores exact previous live owner");
    Require(HelperIdentity(undone) == helperFirst && ThumbnailIdentity(thumbnails, undone) == thumbFirst, "undo may safely reuse the previous content owner key");
    project.AssetUndoStack()->redo(); const auto redone = Capture(project);
    Require(SameWorldTerrainSources(replacement, redone), "redo restores replacement identity");
    project.AssetUndoStack()->undo(); Import(project, QStringLiteral("Fixture.bin"), Payload("CCC"));
    const auto branch = Capture(project);
    Require(!project.AssetUndoStack()->canRedo() && !SameWorldTerrainSources(branch, replacement)
        && HelperIdentity(branch) != HelperIdentity(replacement) && ThumbnailIdentity(thumbnails, branch) != ThumbnailIdentity(thumbnails, replacement), "new undo branch with same path and size cannot inherit old keys");
    const auto beforeRevision = project.editRevision_.Revision();
    Require(project.editRevision_.Observe({{"fixture", "changed"}}, "fixture edit revision").Succeeded(), "advance real edit revision");
    const auto revised = Capture(project);
    Require(project.editRevision_.Revision() != beforeRevision && SameWorldTerrainSources(branch, revised)
        && HelperIdentity(revised) == HelperIdentity(branch) && ThumbnailIdentity(thumbnails, revised) == ThumbnailIdentity(thumbnails, branch), "unrelated map revision cannot invalidate immutable resources");
    const auto beforeGeneration = project.editRevision_.Generation();
    Require(project.editRevision_.Reset().Succeeded(), "reset real edit generation");
    const auto regenerated = Capture(project);
    Require(project.editRevision_.Generation() != beforeGeneration && SameWorldTerrainSources(revised, regenerated)
        && HelperIdentity(regenerated) == HelperIdentity(revised) && ThumbnailIdentity(thumbnails, regenerated) == ThumbnailIdentity(thumbnails, revised), "task generation is independent of immutable resource keys");
    auto ambiguous = regenerated; Entry(ambiguous, "Fixture.bin").ambiguous = true;
    Require(HelperIdentity(ambiguous) != HelperIdentity(regenerated)
        && ThumbnailIdentity(thumbnails, ambiguous) != ThumbnailIdentity(thumbnails, regenerated), "ambiguity participates in both long-lived keys");
    auto invalid = regenerated; Entry(invalid, "Fixture.bin").ownedPayloadVersion = 0;
    Require(!WorldPathingHelperResourceIdentity(invalid, 7).Succeeded() && !WorldResourceReader::Open(invalid).Succeeded(),
        "hand-built owned snapshot without controlled version is explicitly unavailable");
    const auto invalidKey = ThumbnailIdentity(thumbnails, invalid);
    const auto invalidResult = thumbnails.Lookup(invalidKey);
    Require(invalidResult && !invalidResult->issue.isEmpty() && invalidResult->image.isNull(), "thumbnail reports missing owned version instead of reusing a successful image");
}

void WeakVersionsRejectAliasesAndKeepCompleteBatchesStable() {
    QTemporaryDir directory; Require(directory.isValid(), "weak version temporary directory");
    const auto fixture = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    std::weak_ptr<const std::vector<std::byte>> released;
    {
        QtProject::EditorProject project; BindProject(project, fixture);
        auto payload = Payload("memo is weak"); released = payload;
        project.pendingImports_.push_back({QStringLiteral("Owned.bin"), {}, static_cast<qint64>(payload->size()), payload});
        const auto snapshot = Capture(project); payload.reset();
        project.pendingImports_.clear();
        Require(!released.expired() && Entry(snapshot, "Owned.bin").ownedPayload, "snapshot strongly owns payload after project removes it");
    }
    Require(released.expired(), "version memo cannot retain bytes after project and snapshot release them");
    QtProject::EditorProject project; BindProject(project, fixture);
    const std::vector<std::byte> backing{std::byte{6}};
    const auto alias = [&] { return std::shared_ptr<const std::vector<std::byte>>(&backing, [](const auto*) {}); };
    auto ownerOne = alias();
    project.pendingImports_ = {{QStringLiteral("Alias.bin"), {}, 1, ownerOne}};
    auto first = Capture(project); const auto firstVersion = Entry(first, "Alias.bin").ownedPayloadVersion;
    auto ownerTwo = alias();
    project.pendingImports_ = {{QStringLiteral("Alias.bin"), {}, 1, ownerTwo}};
    const auto second = Capture(project);
    Require(ownerOne.get() == ownerTwo.get() && Entry(second, "Alias.bin").ownedPayloadVersion != firstVersion,
        "same raw object address with distinct live ownership never shares version");
    ownerOne.reset(); first = {}; // 使旧control block过期；同地址新owner仍须取得新版本。
    project.pendingImports_ = {{QStringLiteral("Alias.bin"), {}, 1, alias()}};
    const auto afterExpiry = Capture(project);
    Require(Entry(afterExpiry, "Alias.bin").ownedPayloadVersion != firstVersion
        && Entry(afterExpiry, "Alias.bin").ownedPayloadVersion != Entry(second, "Alias.bin").ownedPayloadVersion,
        "expired ownership cannot create address-ABA cache reuse");
    project.pendingImports_.clear();
    std::vector<QtProject::EditorProject::ImportPayload> batch;
    batch.reserve(1025);
    for (std::size_t index = 0; index < 1025; ++index) {
        batch.push_back({QStringLiteral("Batch/%1.bin").arg(static_cast<qulonglong>(index)), Payload("x")});
    }
    Require(project.AddImportPayloads(batch, true, QStringLiteral("complete owned batch")).isEmpty(), "publish one real 1025-owner transaction");
    const auto complete = Capture(project), repeated = Capture(project), third = Capture(project);
    WorldThumbnailCache thumbnails(nullptr);
    Require(SameWorldTerrainSources(complete, repeated) && SameWorldTerrainSources(complete, third)
        && HelperIdentity(complete) == HelperIdentity(third)
        && ThumbnailIdentity(thumbnails, complete) == ThumbnailIdentity(thumbnails, third),
        "1025 live owners retain every identity across complete fixed-order captures");
    Require(complete.ownedIdentityMetadataCapacityBytes > 0
        && complete.ownedIdentityMetadataCapacityBytes <= WorldOwnedIdentityLimits{}.maxMetadataBytes, "actual identity vector capacity is accounted");
    const auto stablePeak = third.ownedIdentityMetadataCapacityBytes;
    Require(stablePeak > 1 && repeated.ownedIdentityMetadataCapacityBytes == stablePeak, "warm complete batches have a stable observed metadata peak");
    const auto warmed = Capture(project);
    Require(SameWorldTerrainSources(third, warmed) && warmed.ownedIdentityMetadataCapacityBytes == stablePeak,
        "one more complete warm capture confirms unchanged sources and metadata peak");
    // 固定warm批次的旧registry/live/inputs容量不变，peak-1在准备新next容量时拒绝。
    const auto lateRefused = CaptureWorldTerrainSources(project, std::numeric_limits<std::size_t>::max(), {stablePeak - 1});
    Require(!lateRefused.Succeeded() && !lateRefused.value
        && lateRefused.diagnostics.front().code == "WORLD_ASSET_IDENTITY_BUDGET", "tightened warm peak refuses the next registry after scratch preparation");
    const auto afterLateBudget = Capture(project);
    Require(SameWorldTerrainSources(complete, afterLateBudget) && afterLateBudget.ownedIdentityMetadataCapacityBytes == stablePeak,
        "late metadata refusal leaves every accepted owner-view identity and warm capacity unchanged");
    const auto refused = CaptureWorldTerrainSources(project, std::numeric_limits<std::size_t>::max(), {1});
    Require(!refused.Succeeded() && !refused.value && refused.diagnostics.front().code == "WORLD_ASSET_IDENTITY_BUDGET", "tight metadata budget returns no partial source");
    const auto afterBudget = Capture(project);
    Require(SameWorldTerrainSources(complete, afterBudget), "budget refusal does not evict live identities or publish partial versions");
    const auto enlarged = CaptureWorldTerrainSources(project, std::numeric_limits<std::size_t>::max(),
        {WorldOwnedIdentityLimits{}.maxMetadataBytes + 1});
    Require(!enlarged.Succeeded(), "identity metadata hard budget cannot be enlarged");
    const auto batchImports = project.pendingImports_;
    project.pendingImports_.clear();
    const auto idle = Capture(project);
    Require(std::none_of(idle.entries.begin(), idle.entries.end(), [](const auto& entry) { return static_cast<bool>(entry.ownedPayload); })
        && idle.ownedIdentityMetadataCapacityBytes > 0
        && idle.ownedIdentityMetadataCapacityBytes <= WorldOwnedIdentityLimits{}.maxMetadataBytes,
        "zero-owned capture still accounts the resident weak registry capacity");
    const auto idleRefused = CaptureWorldTerrainSources(project, std::numeric_limits<std::size_t>::max(), {1});
    Require(!idleRefused.Succeeded() && !idleRefused.value
        && idleRefused.diagnostics.front().code == "WORLD_ASSET_IDENTITY_BUDGET", "zero-owned capture cannot bypass the resident metadata budget");
    project.pendingImports_ = batchImports;
    Require(SameWorldTerrainSources(complete, Capture(project)), "idle capture and its budget refusal do not evict live identities");

    struct Views { std::vector<std::byte> a{std::byte{1}}, b{std::byte{2}}; };
    auto storage = std::make_shared<Views>();
    const std::shared_ptr<const std::vector<std::byte>> viewA(storage, &storage->a), viewB(storage, &storage->b);
    project.pendingImports_ = {{QStringLiteral("ViewA.bin"), {}, 1, viewA}, {QStringLiteral("ViewB.bin"), {}, 1, viewB}};
    const auto views = Capture(project), viewsAgain = Capture(project);
    Require(Entry(views, "ViewA.bin").ownedPayloadVersion != Entry(views, "ViewB.bin").ownedPayloadVersion
        && SameWorldTerrainSources(views, viewsAgain), "one live owner with different views has distinct stable identities");
    const auto validImports = project.pendingImports_;
    const std::shared_ptr<const std::vector<std::byte>> ownerless(std::shared_ptr<const std::vector<std::byte>>{}, &backing);
    project.pendingImports_ = {{QStringLiteral("Ownerless.bin"), {}, 1, ownerless}};
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        const auto invalid = CaptureWorldTerrainSources(project);
        Require(!invalid.Succeeded() && !invalid.value && invalid.diagnostics.front().code == "WORLD_ASSET_IDENTITY", "ownerless nonempty alias is refused rather than reissued each capture");
    }
    project.pendingImports_ = validImports;
    Require(SameWorldTerrainSources(views, Capture(project)), "invalid ownership does not invalidate accepted owner-view identities");
}

void StaticReadProvenanceRecordsMapDiskAndActualGameContainers() {
    QTemporaryDir directory; Require(directory.isValid(), "static provenance temporary directory");
    auto sources = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
    const auto nestedPath = sources.archivePath.parent_path() / L"nested.mpq";
    const std::vector<Mpq::MpqBuildFile> nestedFiles{{"NestedOnly.bin", {std::byte{4}}}};
    Require(Mpq::WriteMpqArchive(nestedPath, nestedFiles).Succeeded(), "write nested source fixture");
    QFile nested(QString::fromStdWString(nestedPath.wstring()));
    Require(nested.open(QIODevice::ReadOnly), "read original nested fixture bytes");
    const auto raw = nested.readAll(); nested.close();
    std::vector<std::byte> nestedBytes;
    for (const auto value : raw) nestedBytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(value)));
    const auto nestedSha = Sha256(nestedBytes); Require(nestedSha.Succeeded(), "hash actual nested fixture");
    sources.gameRoot = sources.archivePath.parent_path() / L"game"; sources.mainTileset = 'L';
    std::filesystem::create_directory(sources.gameRoot);
    const std::vector<Mpq::MpqBuildFile> gameFiles{{"L.mpq", std::move(nestedBytes)},
        {"GameOnly.bin", {std::byte{7}}}, {"Fixture.bin", {std::byte{9}}}};
    const std::vector<Mpq::MpqBuildFile> patchFiles{{"GameOnly.bin", {std::byte{8}}}};
    Require(Mpq::WriteMpqArchive(sources.gameRoot / L"War3.mpq", gameFiles).Succeeded()
        && Mpq::WriteMpqArchive(sources.gameRoot / L"War3Patch.mpq", patchFiles).Succeeded(), "write competing game containers");
    auto opened = WorldResourceReader::Open(sources); Require(opened.Succeeded(), "open actual source fixture");
    const auto located = (*opened.value)->Resolver().Locate("Fixture.bin");
    Require(located.Succeeded() && !located.value->readProvenance, "World Locate leaves unread provenance unknown");
    const auto map = (*opened.value)->Resolver().Read("Fixture.bin");
    Require(map.Succeeded() && map.value->bytes == std::vector<std::byte>{std::byte{1},std::byte{2},std::byte{3}}
        && map.value->location.readProvenance, "map bytes win over the competing game member");
    const auto& mapWinner = *map.value->location.readProvenance;
    Require(mapWinner.origin == Resources::ResourceReadOrigin::MapArchive
        && mapWinner.containerIdentity == PathText(sources.archivePath) && mapWinner.memberPath == "Fixture.bin"
        && mapWinner.sourceContext == sources.archiveSha && map.value->location.sourcePath == "FIXTURE.BIN",
        "map archive path and actual member are separate from the canonical read key");
    const auto game = (*opened.value)->Resolver().Read("GameOnly.bin");
    Require(game.Succeeded() && game.value->bytes == patchFiles.front().data && game.value->location.readProvenance,
        "game read actually uses the patch container");
    const auto& gameWinner = *game.value->location.readProvenance;
    Require(gameWinner.origin == Resources::ResourceReadOrigin::GameArchive
        && gameWinner.containerIdentity == "war3patch.mpq" && gameWinner.memberPath == "GAMEONLY.BIN"
        && gameWinner.sourceContext == PathText(sources.gameRoot), "game root is context, not the winning archive identity");
    const auto inner = (*opened.value)->Resolver().Read("NestedOnly.bin");
    Require(inner.Succeeded() && inner.value->bytes == nestedFiles.front().data && inner.value->location.readProvenance
        && inner.value->location.readProvenance->containerIdentity == "war3.mpq|L.mpq|sha256:" + *nestedSha.value,
        "same-call nested winner retains the parent, member and nested byte SHA without path guessing");

    const auto diskPath = sources.archivePath.parent_path() / L"session.bin";
    QFile disk(QString::fromStdWString(diskPath.wstring()));
    Require(disk.open(QIODevice::WriteOnly | QIODevice::NewOnly) && disk.write("disk", 4) == 4, "write session file fixture");
    disk.close();
    auto diskSources = sources; diskSources.entries.front().diskPath = diskPath;
    auto diskReader = WorldResourceReader::Open(diskSources); Require(diskReader.Succeeded(), "open session file override");
    const auto diskRead = (*diskReader.value)->Resolver().Read("Fixture.bin");
    Require(diskRead.Succeeded() && diskRead.value->bytes == *Payload("disk") && diskRead.value->location.readProvenance
        && diskRead.value->location.readProvenance->origin == Resources::ResourceReadOrigin::SessionFile
        && diskRead.value->location.readProvenance->containerIdentity == PathText(diskPath)
        && diskRead.value->location.readProvenance->sourceContext == sources.archiveSha,
        "session disk winner describes the actual verified file, not the old map or game member");
    diskSources.entries.front().diskPath = sources.archivePath.parent_path() / L"missing.bin";
    auto refused = WorldResourceReader::Open(diskSources); Require(refused.Succeeded(), "defer disk content reading until requested");
    const auto failed = (*refused.value)->Resolver().Read("Fixture.bin");
    Require(!failed.Succeeded() && !failed.value && failed.diagnostics.front().code == "RESOURCE_READ_FAILED"
        && std::any_of(failed.diagnostics.begin(), failed.diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.code == "WORLD_ASSET_READ"; }),
        "unreadable selected session file cannot fall back to a real map or game member");
}

void OptionalLocalArchiveParticipatesInWorldSourceLeases() {
    for (const bool present : {false, true}) {
        QTemporaryDir directory; Require(directory.isValid(), "local source lease temporary directory");
        auto sources = Fixture(std::filesystem::path(directory.path().toStdWString()) / L"source.w3x");
        sources.gameRoot = sources.archivePath.parent_path() / L"game";
        Require(std::filesystem::create_directory(sources.gameRoot), "create original local source game directory");
        const std::vector<Mpq::MpqBuildFile> base{{"LocalSource.bin", {std::byte{1}}}};
        const std::vector<Mpq::MpqBuildFile> expansion{{"LocalSource.bin", {std::byte{2}}}};
        const std::vector<Mpq::MpqBuildFile> local{{"LocalSource.bin", {std::byte{3}}}};
        Require(Mpq::WriteMpqArchive(sources.gameRoot / L"war3.mpq", base).Succeeded()
            && Mpq::WriteMpqArchive(sources.gameRoot / L"war3x.mpq", expansion).Succeeded(), "write lower original game archive layers");
        const auto localPath = sources.gameRoot / L"war3local.mpq";
        if (present) Require(Mpq::WriteMpqArchive(localPath, local).Succeeded(), "write original optional local game archive");
        const auto reader = WorldResourceReader::Open(sources); Require(reader.Succeeded(), "open optional-local world reader");
        const auto read = (*reader.value)->Resolver().Read("LocalSource.bin");
        Require(read.Succeeded() && read.value && read.value->location.readProvenance
            && read.value->bytes == (present ? local.front().data : expansion.front().data)
            && read.value->location.readProvenance->containerIdentity == (present ? "war3local.mpq" : "war3x.mpq"),
            "world resource content and actual winning source include the optional local archive");
        Require((*reader.value)->VerifyCurrentSource().Succeeded(), "fresh optional-local source lease verifies");
        if (present) {
            const auto before = Sha256File(localPath); Require(before.Succeeded(), "hash leased local archive");
            const auto writer = CreateFileW(localPath.c_str(), GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            const auto error = GetLastError();
            if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
            Require(writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION,
                "actual local game source is protected by the same deny-write archive lease domain");
            Require(Sha256File(localPath).value == before.value && (*reader.value)->VerifyCurrentSource().Succeeded(),
                "refused local source write keeps the actual source identity valid");
        } else {
            Require(Mpq::WriteMpqArchive(localPath, local).Succeeded(), "add previously absent optional local archive");
            const auto stale = (*reader.value)->VerifyCurrentSource();
            Require(!stale.Succeeded() && !stale.diagnostics.empty() && stale.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
                "adding a higher-priority local archive invalidates the old world source even when it was absent at capture");
        }
    }
}

WorldTerrainSources HeightFixture(const std::filesystem::path& path, bool complete) {
    std::vector<Mpq::MpqBuildFile> files;
    for (const auto& profile : MapData::kClassicProfiles)
        if (complete || std::string_view(profile.path) == "UI/MiscData.txt")
            files.push_back({profile.path, *Payload(std::string_view(profile.path) == "UI/MiscData.txt"
                ? "[Terrain]\nMaxHeight=1280\n" : "")});
    Require(Mpq::WriteMpqArchive(path, files).Succeeded(), "write original map height profile fixture");
    const auto digest = Sha256File(path); Require(digest.Succeeded(), "hash height fixture");
    WorldTerrainSources sources; sources.archivePath = path; sources.archiveSha = *digest.value; sources.mainTileset = 'L';
    for (const auto& file : files)
        sources.entries.push_back({file.name, file.name, {}, static_cast<std::int64_t>(file.data.size())});
    return sources;
}

void HeightOwnerUsesActualMapAndOwnedWinnersWithoutReaderLifetime() {
    QTemporaryDir directory; Require(directory.isValid(), "height owner temporary directory");
    const auto fixture = HeightFixture(std::filesystem::path(directory.path().toStdWString()) / L"height.w3x", true);
    QtProject::EditorProject project; BindProject(project, fixture);
    const auto sources = Capture(project);
    auto reader = WorldResourceReader::Open(sources); Require(reader.Succeeded(), "open map height reader");
    const auto mapRules = (*reader.value)->CaptureHeightRules('L');
    Require(mapRules.Succeeded() && mapRules.value && (*mapRules.value)->HeightMaximumCliffLevel() == 12,
        "complete map profiles provide actual nondefault M without any game root");
    Require((*reader.value)->VerifyHeightRules(**mapRules.value).Succeeded(), "captured map owner verifies through its reader");
    auto other = WorldResourceReader::Open(sources); Require(other.Succeeded(), "open distinct reader for the same source");
    Require(!(*other.value)->VerifyHeightRules(**mapRules.value).Succeeded(), "same map does not forge another reader's height capability");
    Import(project, QStringLiteral("UI/MiscData.txt"), Payload("[Terrain]\nMaxHeight=1024\n"));
    const auto ownedSources = Capture(project);
    Require(!SameWorldTerrainSources(sources, ownedSources), "owned profile replacement invalidates world capture identity");
    auto ownedReader = WorldResourceReader::Open(ownedSources); Require(ownedReader.Succeeded(), "open owned height reader");
    const auto ownedRules = (*ownedReader.value)->CaptureHeightRules('L');
    Require(ownedRules.Succeeded() && (*ownedRules.value)->HeightMaximumCliffLevel() == 10,
        "owned profile wins over an actual map profile rather than using the map's old maximum");
    ownedReader.value->reset(); reader.value->reset(); other.value->reset();
    Require((*ownedRules.value)->VerifyCurrentSource().Succeeded() && (*mapRules.value)->VerifyCurrentSource().Succeeded(),
        "immutable height owner retains independent read leases after mutable readers are destroyed");
    const auto writer = CreateFileW(sources.archivePath.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto error = GetLastError();
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    Require(writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION,
        "published height owner still denies writes to the actual map source");
}

void HeightDiskGuardIsImmutableAndTracksReplacements() {
    QTemporaryDir directory; Require(directory.isValid(), "height disk guard temporary directory");
    auto sources = HeightFixture(std::filesystem::path(directory.path().toStdWString()) / L"height.w3x", true);
    const auto disk = sources.archivePath.parent_path() / L"profile.txt";
    { QFile output(QString::fromStdWString(disk.wstring())); Require(output.open(QIODevice::WriteOnly)
        && output.write("[Terrain]\nMaxHeight=1024\n") == 25, "write disk profile fixture"); }
    auto& entry = Entry(sources, "UI/MiscData.txt"); entry.diskPath = disk; entry.size = 25;
    auto reader = WorldResourceReader::Open(sources); Require(reader.Succeeded(), "open disk height reader");
    const auto captured = (*reader.value)->CaptureHeightRules('L');
    Require(captured.Succeeded() && (*captured.value)->HeightMaximumCliffLevel() == 10, "session disk profile is the actual winner");
    reader.value->reset();
    Require((*captured.value)->VerifyCurrentSource().Succeeded(), "disk height source survives reader destruction");
    const auto writer = CreateFileW(disk.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const auto error = GetLastError();
    if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
    Require(writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION, "published height owner locks actual disk profile against writes");
    const auto retained = disk.parent_path() / L"retained-profile.txt";
    Require(MoveFileExW(disk.c_str(), retained.c_str(), 0) != FALSE, "rename original test profile while delete-sharing lease survives");
    { QFile replacement(QString::fromStdWString(disk.wstring())); Require(replacement.open(QIODevice::WriteOnly)
        && replacement.write("[Terrain]\nMaxHeight=1280\n") == 25, "install distinct test profile at the old path"); }
    const auto stale = (*captured.value)->VerifyCurrentSource();
    Require(!stale.Succeeded() && stale.diagnostics.front().code == "WORLD_ASSET_SOURCE_CHANGED",
        "old immutable owner rejects replacement profile path without a reread or content SHA");
}

void HeightRulesRespectGameFallbackAndHigherLayerAbsence() {
    QTemporaryDir directory; Require(directory.isValid(), "height fallback temporary directory");
    auto sources = HeightFixture(std::filesystem::path(directory.path().toStdWString()) / L"height.w3x", false);
    sources.gameRoot = sources.archivePath.parent_path() / L"game";
    Require(std::filesystem::create_directory(sources.gameRoot), "create height game source root");
    std::vector<Mpq::MpqBuildFile> base;
    for (const auto& profile : MapData::kClassicProfiles)
        base.push_back({profile.path, *Payload(std::string_view(profile.path) == "UI/MiscData.txt"
            ? "[Terrain]\nMaxHeight=1536\n" : "")});
    const std::vector<Mpq::MpqBuildFile> expansion{{"Unrelated.bin", {std::byte{1}}}}, local{{"Unrelated.bin", {std::byte{2}}}};
    Require(Mpq::WriteMpqArchive(sources.gameRoot / L"war3.mpq", base).Succeeded()
        && Mpq::WriteMpqArchive(sources.gameRoot / L"war3x.mpq", expansion).Succeeded(),
        "write original game profiles and expansion");
    auto reader = WorldResourceReader::Open(sources); Require(reader.Succeeded(), "open fallback height source");
    const auto rules = (*reader.value)->CaptureHeightRules('L');
    Require(rules.Succeeded() && (*rules.value)->HeightMaximumCliffLevel() == 12,
        "map profile wins while other fixed-chain profiles use strict game fallback");
    reader.value->reset();
    Require(Mpq::WriteMpqArchive(sources.gameRoot / L"war3local.mpq", local).Succeeded(),
        "add higher-priority original test game archive");
    Require(!(*rules.value)->VerifyCurrentSource().Succeeded(), "published height guard notices a new higher-priority game archive");
}
}
int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        VerifiedLeaseSkipsHashWithoutSharingTheReader();
        LiveVerifiedLeaseIsSharedAcrossIndependentOpens();
        ReplacementWithIdenticalBytesDoesNotReuseOldIdentity();
        OwnedImportsWinAndKeepAnimationProvenance();
        EmptyOwnedOverridesAndPerResourceBudgetsRemainLocal();
        ReplacementUndoRedoAndBranchesInvalidateLongLivedKeys();
        WeakVersionsRejectAliasesAndKeepCompleteBatchesStable();
        StaticReadProvenanceRecordsMapDiskAndActualGameContainers();
        OptionalLocalArchiveParticipatesInWorldSourceLeases();
        HeightOwnerUsesActualMapAndOwnedWinnersWithoutReaderLifetime();
        HeightDiskGuardIsImmutableAndTracksReplacements();
        HeightRulesRespectGameFallbackAndHigherLayerAbsence();
        std::cout << "world-resource-reader: source lease, owned payload and cache identity regressions passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "world-resource-reader: " << error.what() << '\n';
        return 1;
    }
}
