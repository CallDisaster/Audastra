#include "MainWindow.h"
#include "GlobalSearchDialog.h"

#include <QLineEdit>
#include <QPointer>

#include <algorithm>

War3Map::QtApp::ProjectSearchIndexer& MainWindow::SearchIndexer() {
    if (!searchIndexer_) {
        War3Map::QtApp::ProjectSearchIndexer::Host host;
        host.window = [this] { return commandWindowId_; };
        host.revision = [this] { return CommandContextRevision(); };
        host.watched = [this] {
            return (globalSearchDialog_ && globalSearchDialog_->isVisible()) || (commandPalette_ && commandPalette_->ShowsContent());
        };
        host.refreshed = [this] {
            const QPointer<MainWindow> window(this);
            if (globalSearchDialog_ && globalSearchDialog_->isVisible()) globalSearchDialog_->Reload();
            if (window && commandPalette_ && commandPalette_->ShowsContent()) commandPalette_->Refresh();
        };
        searchIndexer_ = std::make_unique<War3Map::QtApp::ProjectSearchIndexer>(*project_, std::move(host));
    }
    return *searchIndexer_;
}

War3Map::Result<War3Map::Services::ProjectSearchPage> MainWindow::QueryProjectSearchPage(std::string_view query,
    const War3Map::Services::ProjectSearchOptions& options, std::size_t pageLimit,
    const War3Map::Services::ProjectSearchCursor* cursor) {
    auto& indexer = SearchIndexer();
    indexer.Refresh();
    const auto index = indexer.Latest();
    if (!index.Succeeded()) return {std::nullopt, index.diagnostics};
    return War3Map::Services::SearchProjectPage(**index.value, query, options, pageLimit, cursor);
}

void MainWindow::ActivateSearchImportedFile(const War3Map::Services::ProjectSearchRow& row) {
    std::optional<War3Map::QtProject::AssetEntry> selected;
    for (const auto& asset : SearchIndexer().Assets()) {
        const auto identity = (asset.Pending() ? "pending/" + asset.path : asset.originalPath).toUtf8().toStdString();
        if (identity != row.rowKey) continue;
        if (selected || asset.ambiguous) { ShowStatusMessage(tr("资源路径有多份来源，不能选择其中一份定位")); return; }
        selected = asset;
    }
    if (!selected) {
        ShowStatusMessage(tr("资源已变化，请重新搜索")); return;
    }
    Navigate({"assets", "file", selected->path, {{"stableIdentity", true},
        {"sourceIdentity", QString::fromUtf8(row.rowKey.data(), static_cast<qsizetype>(row.rowKey.size()))}}});
}

void MainWindow::ShowGlobalSearch() {
    if (!globalSearchDialog_) {
        const QPointer<MainWindow> window(this);
        globalSearchDialog_ = new War3Map::QtApp::GlobalSearchDialog(
            [window](std::string_view query, const War3Map::Services::ProjectSearchOptions& options, std::size_t pageLimit,
                const War3Map::Services::ProjectSearchCursor* cursor) {
                if (window) return window->QueryProjectSearchPage(query, options, pageLimit, cursor);
                return War3Map::Result<War3Map::Services::ProjectSearchPage>::Failure("Qt.Search", "PROJECT_SEARCH_WINDOW_CLOSED", "工程窗口已关闭。");
            }, [window](const War3Map::Services::ProjectSearchRow& row) {
                if (window) window->ActivateSearchResult(row);
            }, this);
    }
    globalSearchDialog_->FocusQuery(globalSearch_ ? globalSearch_->text() : QString{});
    SearchIndexer().Refresh(); // 还没有打字就先整理起来
}
