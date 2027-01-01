// 把编辑器里已有的时刻转发到事件总线（shell.events），把模块报来的选中交给选中广播（shell.selection）。
// 这里只新增转发：原有的信号连接和调用先后一条不动。各事件的字段见 War3MapCore/Plugins/CoreEvents.h。
#include "MainWindow.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/CoreEvents.h"

#include <QtGlobal>

#include <utility>

namespace {
namespace EventId = War3Map::Plugins::EventId;
using War3Map::Plugins::EventField;
} // namespace

void MainWindow::PublishEvent(std::string_view id, std::vector<War3Map::Plugins::EventField> fields) {
    const auto status = events_.Publish(id, std::move(fields));
    // 字段和契约对不上是转发的这一处写错了；编辑器照常运行，留一条警告。
    if (!status.Succeeded())
        qWarning("event %s: %s", std::string(id).c_str(),
            status.diagnostics.empty() ? "not published" : status.diagnostics.front().message.c_str());
}

void MainWindow::ConnectShellEvents() {
    // 切模块。外壳构造时恢复布局的那一次在这条连接之前，不转发。
    connect(this, &ShellWindow::CurrentModuleChanged, this, [this](const War3Map::Shell::ModuleId& id) {
        PublishEvent(EventId::kModuleChanged, {EventField::Text("module", id)});
    });
}

void MainWindow::ReportSelection(const War3Map::Plugins::SelectionRecord& selection) {
    (void)selection_.Report(selection);
}

void MainWindow::EndOpenNotice(bool opened) {
    if (opened) openedInside_ = true;
    if (--openNesting_ > 0) return;
    openNesting_ = 0;
    const bool anyOpened = std::exchange(openedInside_, false);
    // 别的程序存过、自己重新载入的，还有 h-Lua 存好再打开的，都还是这份地图：助手正干着活也接着干。
    RefreshAgentMapContext(anyOpened && (mapReload_ == MapReload::ByItself || hluaOutputAdoption_));
    if (anyOpened) NoteMapOpened();
}

void MainWindow::NoteMapOpened() {
    const bool archive = !project_->sourceArchivePath_.empty();
    announcedMapPath_ = War3Map::IO::PathUtf8(archive ? project_->sourceArchivePath_ : project_->projectRoot_);
    mapAnnounced_ = true;
    PublishEvent(EventId::kMapOpened,
        {EventField::Text("path", announcedMapPath_), EventField::Text("kind", archive ? "archive" : "directory"),
            EventField::Number("generation", static_cast<std::int64_t>(project_->editRevision_.Generation()))});
}

void MainWindow::NoteMapClosing() {
    if (!std::exchange(mapAnnounced_, false)) return;
    PublishEvent(EventId::kMapClosed, {EventField::Text("path", std::exchange(announcedMapPath_, {}))});
}

void MainWindow::NoteMapSaving(const std::filesystem::path& target, std::string_view kind) {
    PublishEvent(EventId::kMapSaving, {EventField::Text("target", War3Map::IO::PathUtf8(target)), EventField::Text("kind", std::string(kind))});
}

void MainWindow::NoteMapSaved(const std::filesystem::path& target, std::string_view kind, bool ok) {
    PublishEvent(EventId::kMapSaved,
        {EventField::Text("target", War3Map::IO::PathUtf8(target)), EventField::Text("kind", std::string(kind)), EventField::Flag("ok", ok)});
}

void MainWindow::NoteThemeChanged(const QString& theme) {
    // 主题管理器每次应用都发信号（哪怕没变）；事件只在真的换了的时候发。
    std::string id = theme.toStdString();
    if (id == announcedTheme_) return;
    announcedTheme_ = std::move(id);
    PublishEvent(EventId::kThemeChanged, {EventField::Text("theme", announcedTheme_)});
}
