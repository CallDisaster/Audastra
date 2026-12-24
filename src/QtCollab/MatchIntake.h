#pragma once

#include "WorkerLife.h"
#include "War3MapCore/Collab/RoomProtocol.h"

#include <QObject>
#include <QString>

#include <filesystem>
#include <optional>

namespace War3Map::QtCollab {

// 把发起的人做的那份测试地图收到这台电脑上，房主和来宾都用它：先在差不多的旧文件里找相同的块，缺的再要，收全了整份核对。
// 费时的在线程池里做；不要了，做到一半的就停下，没收完的文件跟着没有。收完的留到换成别的一份或者离开房间：同一份再测就不用再传。
// 文件放在 Map\<地图名>\team 里，名字以 match- 开头。
class MatchIntake final : public QObject {
    Q_OBJECT
public:
    ~MatchIntake() override;

    struct Place {
        std::filesystem::path folder; // 收来的放在这里
        std::filesystem::path like;   // 多半差不多的一份，里面有的就不用传了
    };
    // 要这一份。正在收的就是它时，和 Again 一样。
    // signature：它由哪些块组成；还不知道时空着，会用 Unknown 问，由 Describe 回答。
    void Start(const Collab::MapFile& map, Place place, std::optional<Collab::FileSignature> signature = std::nullopt);
    void Describe(std::optional<Collab::FileSignature> signature); // 为空：对方说的读不懂
    void Write(const std::string& sha256, std::uint32_t block, std::string_view bytes); // 不是正在收的那一份就不理
    void Again(); // 换过连接：没得到回答的再问一次
    void Stop();  // 没收完的不要了
    [[nodiscard]] const Collab::MapFile& Map() const noexcept { return map_; }

signals:
    void Unknown();
    void Missing(const std::vector<War3Map::Collab::BlockRange>& ranges); // 还缺这些块，请去要
    void Progress(int percent);
    void Here(const QString& file);
    void Failed(const QString& reason);

private:
    enum class Step { Idle, Asking, Building, Receiving, Checking };
    struct Part;
    struct Made { std::shared_ptr<Part> part; std::string failed; };
    template <class Work> void Run(Work work, void (MatchIntake::*done)(Made));
    void Build(Collab::FileSignature signature);
    void Built(Made made);
    void Check();
    void Checked(Made made);
    void Report();
    void Fail(const std::string& reason);

    Step step_ = Step::Idle;
    Collab::MapFile map_, hereMap_; // 正在收的；here_ 是哪一份
    Place place_;
    std::shared_ptr<Part> part_, here_;
    int percent_ = -1;
    std::shared_ptr<std::atomic_bool> stop_; // 正在后台做的那件事
    WorkerLife life_;
};

// 编辑器被强行关掉时留下的，别的编辑器正用着的删不掉。library：Map 文件夹。
void SweepMatchFiles(const std::filesystem::path& library);

} // namespace War3Map::QtCollab
