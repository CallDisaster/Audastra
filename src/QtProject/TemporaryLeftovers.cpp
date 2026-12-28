#include "TemporaryLeftovers.h"
#include "../QtCommon/TemporaryFolders.h"

#include <QCoreApplication>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>

#include <Windows.h>
#include <TlHelp32.h>

namespace War3Map::QtProject {
namespace {
constexpr int kFolderDays = 1;
constexpr int kScriptDays = 14;

// 里面全是普通的文件和文件夹，没有链接。给了 only 时只能直接放着名字合得上的文件。
bool OnlyOwnFiles(const QString& folder, const QRegularExpression* only) {
    QDirIterator entries(folder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (entries.hasNext()) {
        const auto entry = entries.nextFileInfo();
        if (entry.isSymLink() || entry.isJunction()) return false;
        if (only && (!entry.isFile() || !only->match(entry.fileName()).hasMatch())) return false;
    }
    return true;
}

int RemoveFolders(const QString& root, const QRegularExpression& name, const QDateTime& before, const QRegularExpression* only = nullptr) {
    int removed = 0;
    for (const auto& folder : QDir(root).entryInfoList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (!name.match(folder.fileName()).hasMatch() || folder.isSymLink() || folder.isJunction()) continue;
        const auto created = folder.birthTime();
        if (!created.isValid() || created >= before || folder.lastModified() >= before || !OnlyOwnFiles(folder.filePath(), only)) continue;
        if (QDir(folder.filePath()).removeRecursively()) ++removed;
    }
    return removed;
}

std::wstring MarkOf(DWORD process) { return kEditorMark + std::to_wstring(process); }
bool Marked(DWORD process) {
    const HANDLE mark = OpenEventW(SYNCHRONIZE, FALSE, MarkOf(process).c_str());
    if (!mark) return GetLastError() == ERROR_ACCESS_DENIED; // 以管理员身份开着的
    CloseHandle(mark);
    return true;
}
} // namespace

int RemoveTemporaryLeftovers(const QString& temporaryRoot, const QDateTime& now) {
    using namespace QtCommon;
    static const QRegularExpression opened(QStringLiteral("^(?:%1|%2|%3)[A-Za-z0-9]{6}$").arg(QLatin1String(kMapFolderPrefix),
        QLatin1String(kProjectFolderPrefix), QLatin1String(kCampaignObjectsPrefix)));
    static const QRegularExpression created(QStringLiteral("^%1[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$").arg(QLatin1String(kNewMapFolderPrefix)));
    // 测试副本先在这里做好再复制过去（Services::SaveMapTestCopyOutside），里面是整张地图。
    static const QRegularExpression copied(QStringLiteral("^audastra-.+-\\d+-\\d+-\\d+$")), candidate(QStringLiteral("^(?:candidate\\.w3x|\\.forge-candidate-[0-9-]+\\.tmp)$"));
    static const QRegularExpression script(QStringLiteral("^save-\\d+-\\d+$")); // Services::PrepareScriptSave
    if (temporaryRoot.isEmpty() || !QFileInfo(temporaryRoot).isDir()) return 0;
    const auto before = now.addDays(-kFolderDays);
    return RemoveFolders(temporaryRoot, opened, before) + RemoveFolders(temporaryRoot, created, before)
        + RemoveFolders(temporaryRoot, copied, before, &candidate)
        + RemoveFolders(QDir(temporaryRoot).filePath(QStringLiteral("War3MapEditor/script-build")), script, now.addDays(-kScriptDays));
}

void MarkEditorRunning() {
    [[maybe_unused]] static const HANDLE mark = CreateEventW(nullptr, TRUE, FALSE, MarkOf(GetCurrentProcessId()).c_str());
}

bool AnotherEditorRunning() {
    const auto own = QFileInfo(QCoreApplication::applicationFilePath()).fileName().toStdWString();
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true;
    const auto close = qScopeGuard([snapshot] { CloseHandle(snapshot); });
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    BOOL more = Process32FirstW(snapshot, &entry);
    if (!more) return true;
    for (; more; more = Process32NextW(snapshot, &entry))
        if (entry.th32ProcessID != GetCurrentProcessId()
            && (CompareStringOrdinal(entry.szExeFile, -1, own.c_str(), -1, TRUE) == CSTR_EQUAL || Marked(entry.th32ProcessID))) return true;
    return false;
}

} // namespace War3Map::QtProject
