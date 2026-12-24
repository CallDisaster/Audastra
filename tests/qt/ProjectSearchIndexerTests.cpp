#include "ProjectSearchIndexer.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <QElapsedTimer>
#include <QTest>

#include <memory>
#include <optional>
#include <string>

using namespace War3Map;
using QtApp::ProjectSearchIndexer;
namespace {
// 每个触发器一个动作、一个参数。三千个触发器就是九千行，在后台整理；九千个时动作和参数还要分段抄；几个触发器当场整理。
struct Fixture {
    QtProject::EditorProject project;
    int content = 1, refreshed = 0;
    bool watched = false;
    std::unique_ptr<ProjectSearchIndexer> indexer;

    [[nodiscard]] std::string Revision() const { return "indexer-test/" + std::to_string(content); }
    bool Initialize(std::uint32_t count) {
        if (!project.editRevision_.Reset().Succeeded()) return false;
        MapData::RegionsDocument regions; MapData::RegionRecord region{};
        region.name = "测试区域"; region.right = region.top = 128; region.creationNumber = 7; regions.entries = {region};
        const auto bytes = regions.Serialize();
        if (!bytes.Succeeded()) return false;
        const MapArchiveMember members[]{{"war3map.w3r", *bytes.value}};
        project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
        project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
        project.triggerDocument_ = std::make_unique<Trigger::TriggerDocument>();
        auto& document = *project.triggerDocument_;
        for (std::uint32_t i = 0; i < count; ++i) {
            Trigger::TriggerRecord trigger; trigger.id = 1 + i; trigger.name.text = "触发器" + std::to_string(i); trigger.ecas = {i};
            Trigger::EcaNode action; action.id = 100000 + i; action.sourceTriggerId = trigger.id; action.name.text = "DisplayText"; action.arguments = {i};
            Trigger::ArgumentNode argument; argument.id = 200000 + i; argument.value.text = "参数" + std::to_string(i);
            document.triggers.push_back(std::move(trigger)); document.ecaNodes.push_back(std::move(action)); document.argumentNodes.push_back(std::move(argument));
        }
        indexer = std::make_unique<ProjectSearchIndexer>(project, ProjectSearchIndexer::Host{[] { return std::string("indexer-test"); },
            [this] { return Revision(); }, [this] { return watched; }, [this] { ++refreshed; }});
        return true;
    }
    // 和主窗口一样：改完再通知内容变了。
    void Rename(std::size_t trigger, std::string name) {
        emit project.TriggerDocumentAboutToChange();
        project.triggerDocument_->triggers[trigger].name.text = std::move(name);
        emit project.TriggerDocumentChanged();
        ++content; indexer->ContentChanged();
    }
};
std::size_t Found(const Result<ProjectSearchIndexer::Index>& index, std::string_view text) {
    if (!index.Succeeded()) return 0;
    const auto page = Services::SearchProjectPage(**index.value, text);
    return page.Succeeded() ? page.value->rows.size() : 0;
}
std::string Code(const Result<ProjectSearchIndexer::Index>& index) { return index.Succeeded() ? std::string{} : index.diagnostics.front().code; }
} // namespace

class ProjectSearchIndexerTests final : public QObject {
    Q_OBJECT
private slots:
    void SmallContentIsReadyAtOnce();
    void LargeContentIsPreparedBehindTheWindow();
    void RequestsGetTheContentOfTheirTimeOrLater();
    void WatchedResultsFollowChangesThatNeverStop();
    void AnotherDocumentAndAClosedWindowAnswerWaitingRequests();
};

void ProjectSearchIndexerTests::SmallContentIsReadyAtOnce() {
    Fixture f; QVERIFY(f.Initialize(5));
    QCOMPARE(Code(f.indexer->Latest()), std::string("PROJECT_SEARCH_PREPARING"));
    f.indexer->Refresh();
    QVERIFY(f.indexer->Current()); QCOMPARE(Found(f.indexer->Latest(), "参数3"), std::size_t{1});
    QCOMPARE(Found(f.indexer->Latest(), "测试区域"), std::size_t{1});
    f.Rename(3, "改了名字");
    QVERIFY(!f.indexer->Current()); QCOMPARE(Found(f.indexer->Latest(), "改了名字"), std::size_t{0}); // 旧的一份先留着
    f.indexer->Refresh();
    QVERIFY(f.indexer->Current()); QVERIFY(Found(f.indexer->Latest(), "改了名字") > 0);
    bool answered = false;
    f.indexer->Request([&](const auto& index) { answered = index.Succeeded() && (*index.value)->revision == f.Revision(); });
    QVERIFY(answered);
    QCOMPARE(f.project.uiCatalogBackgroundReaders_, 0); QCOMPARE(f.refreshed, 0); // 当场整理好的不另外通知
}

void ProjectSearchIndexerTests::LargeContentIsPreparedBehindTheWindow() {
    Fixture f; QVERIFY(f.Initialize(9000));
    f.indexer->Refresh();
    QCOMPARE(Code(f.indexer->Latest()), std::string("PROJECT_SEARCH_PREPARING")); QCOMPARE(f.refreshed, 0);
    QTRY_COMPARE_WITH_TIMEOUT(f.refreshed, 1, 30000);
    QVERIFY(f.indexer->Current());
    const auto behind = f.indexer->Latest(); QVERIFY(behind.Succeeded());
    // 抄一份在后台整理，和直接读现在的内容整理出来的一样。
    QtApp::ProjectSearchCapture capture;
    QVERIFY(capture.Prepare(f.project, "indexer-test", f.project.editRevision_.Generation(), f.Revision()).Succeeded());
    auto borrowed = capture.Borrow(f.project, f.Revision()); QVERIFY(borrowed.Succeeded());
    borrowed.value->triggers = f.project.triggerDocument_.get(); borrowed.value->triggerState = Services::ProjectSearchState::Ready;
    const auto direct = Services::BuildProjectSearchIndex(*borrowed.value); QVERIFY(direct.Succeeded());
    QCOMPARE((*behind.value)->rows.size(), (*direct.value)->rows.size());
    for (std::size_t i = 0; i < (*direct.value)->rows.size(); ++i) {
        const auto& a = (*behind.value)->rows[i]; const auto& b = (*direct.value)->rows[i];
        QVERIFY(a.text == b.text && a.row.stableId == b.row.stableId && a.row.title == b.row.title && a.row.detail == b.row.detail
            && a.row.rawValue == b.row.rawValue && a.row.rowKey == b.row.rowKey);
    }
    for (std::size_t i = 0; i < (*direct.value)->coverage.size(); ++i) {
        QCOMPARE((*behind.value)->coverage[i].state, (*direct.value)->coverage[i].state);
        QCOMPARE((*behind.value)->coverage[i].totalRows, (*direct.value)->coverage[i].totalRows);
    }
    // 没有人看着时内容变了不去整理；下次查询先用旧的一份回答，稍后换成新的。
    f.Rename(8999, "最后一个改名");
    QTest::qWait(600);
    QCOMPARE(f.refreshed, 1); QVERIFY(!f.indexer->Current()); QCOMPARE(f.project.uiCatalogBackgroundReaders_, 0);
    f.indexer->Refresh();
    QVERIFY(Found(f.indexer->Latest(), "触发器8999") > 0 && Found(f.indexer->Latest(), "最后一个改名") == 0);
    QTRY_COMPARE_WITH_TIMEOUT(f.refreshed, 2, 30000);
    QVERIFY(f.indexer->Current() && Found(f.indexer->Latest(), "最后一个改名") > 0);
}

void ProjectSearchIndexerTests::RequestsGetTheContentOfTheirTimeOrLater() {
    Fixture f; QVERIFY(f.Initialize(3000));
    std::optional<std::string> first, second, joined;
    std::size_t firstFound = 1, secondFound = 0;
    f.indexer->Request([&](const auto& index) { first = index.Succeeded() ? (*index.value)->revision : Code(index); firstFound = Found(index, "整理期间改的"); });
    QCOMPARE(f.project.uiCatalogBackgroundReaders_, 1); // 读完以前工程不在原处改函数目录
    f.indexer->Request([&](const auto& index) { joined = index.Succeeded() ? (*index.value)->revision : Code(index); });
    f.Rename(10, "整理期间改的");
    f.indexer->Request([&](const auto& index) { second = index.Succeeded() ? (*index.value)->revision : Code(index); secondFound = Found(index, "整理期间改的"); });
    QVERIFY(!first && !second);
    QTRY_VERIFY_WITH_TIMEOUT(second.has_value(), 60000);
    QCOMPARE(first, std::optional<std::string>("indexer-test/1")); QCOMPARE(joined, first); QCOMPARE(firstFound, std::size_t{0});
    QCOMPARE(second, std::optional<std::string>("indexer-test/2")); QVERIFY(secondFound > 0);
    QCOMPARE(f.project.uiCatalogBackgroundReaders_, 0); QVERIFY(f.indexer->Current());
}

void ProjectSearchIndexerTests::WatchedResultsFollowChangesThatNeverStop() {
    Fixture f; QVERIFY(f.Initialize(3000));
    f.watched = true; f.indexer->Refresh();
    QTRY_COMPARE_WITH_TIMEOUT(f.refreshed, 1, 30000);
    // 每 50 毫秒改一次，从不停下 0.4 秒：照样隔一会儿就换上新的一份。
    QElapsedTimer clock; clock.start();
    int renames = 0;
    while (f.refreshed < 3 && clock.elapsed() < 60000) { f.Rename(20, "一直在改" + std::to_string(++renames)); QTest::qWait(50); }
    QVERIFY(f.refreshed >= 3); QVERIFY(clock.elapsed() >= 3000); // 两次之间差不多隔两秒，不是改一次整理一次
    QTRY_VERIFY_WITH_TIMEOUT(f.indexer->Current(), 30000);
    QVERIFY(Found(f.indexer->Latest(), "一直在改" + std::to_string(renames)) > 0);
}

void ProjectSearchIndexerTests::AnotherDocumentAndAClosedWindowAnswerWaitingRequests() {
    Fixture f; QVERIFY(f.Initialize(3000));
    std::string dropped, replaced, closed;
    f.indexer->Request([&](const auto& index) { dropped = Code(index); });
    f.indexer->Drop();
    QTRY_COMPARE_WITH_TIMEOUT(dropped, std::string("PROJECT_SEARCH_STALE"), 30000);
    QCOMPARE(Code(f.indexer->Latest()), std::string("PROJECT_SEARCH_PREPARING")); // 停下来的那一次不算出错
    f.indexer->Request([&](const auto& index) { replaced = Code(index); });
    QVERIFY(f.project.editRevision_.Reset().Succeeded());
    QTRY_COMPARE_WITH_TIMEOUT(replaced, std::string("PROJECT_SEARCH_STALE"), 30000);
    f.indexer->Request([&](const auto& index) { closed = Code(index); });
    QCOMPARE(f.project.uiCatalogBackgroundReaders_, 1);
    f.indexer.reset();
    QCOMPARE(closed, std::string("PROJECT_SEARCH_WINDOW_CLOSED")); QCOMPARE(f.project.uiCatalogBackgroundReaders_, 0);
}

QTEST_GUILESS_MAIN(ProjectSearchIndexerTests)
#include "ProjectSearchIndexerTests.moc"
