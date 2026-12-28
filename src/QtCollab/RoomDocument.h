#pragma once

#include "AssetSource.h"
#include "War3MapCore/Collab/MapItems.h"
#include "War3MapCore/Collab/ObjectItems.h"
#include "War3MapCore/Collab/SharedWorkspace.h"
#include "War3MapCore/Collab/TerrainItems.h"

#include <QObject>
#include <QPointer>
#include <QString>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QUndoCommand;
class QUndoStack;

namespace War3Map::QtCollab {

// 房间里的一份打开着的地图：收集本机修改、把别人的修改写进文档并刷新界面、让撤销只撤自己的那一步。
// 全部在界面线程。离开房间后撤销栈里的步骤还要用它，所以由会话和这些步骤共同持有。
class RoomDocument final : public QObject, public std::enable_shared_from_this<RoomDocument> {
    Q_OBJECT
public:
    explicit RoomDocument(QtProject::EditorProject& project);
    ~RoomDocument() override;

    [[nodiscard]] Collab::SharedWorkspace& Workspace() noexcept { return workspace_; }
    [[nodiscard]] const Collab::SharedWorkspace& Workspace() const noexcept { return workspace_; }
    // 地图还是进房间时那一份。触发器或函数库整份换掉之后，条目与文档就对不上了。
    [[nodiscard]] bool Current() const;
    using Items = std::map<Collab::ItemKey, Collab::ItemValue>;
    // 房主开房：现在的全部内容（包括没存盘的修改）。
    struct Place { std::uint32_t member = 0, seat = 0; }; // 房间给本机的两个编号，见 WelcomeMessage
    [[nodiscard]] Result<Items> Start(Place place);
    // 来宾：把刚打开的地图里触发器的稳定编号换成房间里的，并给出本机全部内容。
    [[nodiscard]] Result<Items> Join(const std::string& identities, Place place);
    // 房主：磁盘上那份地图（上次打开或保存的内容）对应的编号表，和地图文件一起给来宾。
    [[nodiscard]] Result<std::string> FileIdentities() const;
    // 与房间对照完：对照期间的修改从这里开始算，之后每一步都随时收集。
    void Entered(Place place);
    // 本机当了房主，或者不当了：整理顺序这类只该有一个人做的事，归房主做。
    void SetKeeper(bool keeper);
    // 离开房间：之后新建的内容照平时编号。
    void Left();

    // 现在能不能动文档。保存中、开着对话框或菜单、鼠标按着、有内容写了一半时都要等一等。
    // 马上要关掉这张地图时，正在打开另一张不算忙；从更新窗口里关编辑器时，那个窗口也不算。
    enum class Moment { Any, Closing, Updating };
    [[nodiscard]] bool Idle(Moment moment = Moment::Any) const { return Busy(moment).isEmpty(); }
    [[nodiscard]] QString Busy(Moment moment = Moment::Any) const; // 在等什么，写进运行日志；可以动时为空
    // 返回 true 时先不写别人的修改，例如 AI 的修改正在后台计算。
    void HoldWhile(std::function<bool()> busy) { hold_ = std::move(busy); }
    // 并入已经收到的修改；没有可并的内容时返回空。
    struct Integrated {
        std::vector<Collab::SharedWorkspace::Notice> notices;
        std::vector<Collab::ItemKey> rejected;
        std::vector<Collab::RenamedItem> renamed;  // 和别人新建的重名，已经换了名称
        std::vector<std::string> missingFunctions; // 本机函数库里没有的函数
        std::uint64_t before = 0, after = 0;       // 写进工程前后的编辑修订
        std::vector<StableId> records;             // 动过的触发器、类别和变量
        std::vector<ObjectData::ObjectKey> objects;
        std::vector<Collab::ItemKey> mapItems;     // 动过的单位、装饰物、区域、镜头、声音、文字、地图设置和地形
        std::vector<Collab::ItemKey> assets;       // 动过的导入文件
        bool code = false; // 动过触发器、变量、地图头代码或导入文件：测试地图时会运行
    };
    // withdrawn：不让改的那些刚作废（SharedWorkspace::Withdraw），也从撤销里去掉。
    [[nodiscard]] std::optional<Integrated> Integrate(bool withdrawn = false);
    void NoteHeld(); // 看一遍哪些内容只留在本机，变了就发 HeldChanged
    // 到现在为止让改的修改都交给房间了；没交出去的那些，作废时从撤销里去掉。
    void Sent();
    // “改成我的”：冲突处换成本机的内容。成功后可以撤销。
    void TakeMine(const Collab::SharedWorkspace::Notice& notice, const QString& label);
    // 把别人或自己的一次修改退回去；之后又改过的地方不动，走 UndoBlocked。成功后可以撤销。
    void Revert(const std::vector<Collab::SharedWorkspace::Revision>& revisions, const QString& label);

signals:
    void Edited(const QString& label); // 本机有新的修改要发出去
    void UndoBlocked(int places);      // 撤销或重做时，有几处后来被别人改过，没有动
    void UndoRenamed(const std::vector<War3Map::Collab::RenamedItem>& renamed); // 撤销找回来的内容，原来的名称已经被别人用了
    void UndoRefused(const std::vector<War3Map::Collab::ItemKey>& items); // 这几条写不进地图，撤销或重做没有动它们
    void HeldChanged();                // 只留在本机的内容变了，见 SharedWorkspace::HeldItems
    void Detached();                   // Current() 变为 false

private:
    friend class RoomStep;
    using Revisions = std::vector<Collab::SharedWorkspace::Revision>;
    struct Step { const QUndoCommand* command = nullptr; Revisions revisions; bool sent = false; };
    enum class Area { Triggers, Objects, Map, Assets };
    struct Track {
        QPointer<QUndoStack> stack;
        Area area = Area::Triggers;
        std::size_t part = 0; // 物体类别，或地图资料的撤销分区
        int index = 0;
        std::vector<Step> steps; // 与栈里的命令一一对应
    };
    static constexpr std::size_t kMapTracks = 1 + Collab::ObjectSource::kTypes, kAssetTrack = kMapTracks + MapData::MapDataEditLaneCount;
    [[nodiscard]] bool InRoom() const noexcept { return workspace_.State().Member() != 0; }
    [[nodiscard]] Track& TrackOf(const Collab::ItemKey& key);
    void OnStack(Track& track);
    void CollectLater(); // 不经过撤销栈的修改，等这一步做完再收
    bool Convert(Track& track, bool withdrawn = false); // 有步骤撤不了、去掉了时返回 true
    [[nodiscard]] bool Own(const Step& step) const; // 已经换成按条目撤销的步骤
    [[nodiscard]] bool Forbidden(const Step& step) const; // 动的全是不让改的
    [[nodiscard]] bool Replay(const Revisions& revisions, bool forward, const QString& label);
    void ApplyAsStep(Revisions revisions, const QString& label);
    void EnsureObjects(const std::vector<Collab::ItemKey>& keys);
    void MapWritten(MapDataKind kind);
    void FinishMapWrites();
    void AfterUndo(); // 撤销命令返回以后要接着做的
    void CheckCurrent();
    void Use(Place place);
    void NumberFrom(MapData::CreationNumbers numbers);
    static void Announce(QUndoStack& stack);

    QPointer<QtProject::EditorProject> project_;
    const Trigger::TriggerDocument* triggers_ = nullptr;
    const Trigger::UiCatalog* catalog_ = nullptr;
    std::unique_ptr<Collab::TriggerSource> triggerSource_;
    Collab::ObjectSource objectSource_;
    Collab::MapDataSource mapSource_;
    Collab::TerrainSource terrainSource_;
    AssetSource assetSource_;
    Collab::SharedWorkspace workspace_;
    std::array<Track, kAssetTrack + 1> tracks_; // 触发器、各类物体、地图资料、导入文件
    std::function<bool()> hold_;
    std::vector<Collab::ItemKey> held_;
    MapData::CreationNumbers numbers_;
    bool mapChanged_ = false, wordsRenamed_ = false; // 写完以后还要通知哪些页面
    int busy_ = 0; // 正在写文档或换撤销步骤：这期间撤销栈的变化不是本机修改
    bool detached_ = false, collecting_ = false;
};

} // namespace War3Map::QtCollab
