#pragma once

#include "EditorProject.h"
#include "War3MapCore/Collab/SharedWorkspace.h"

#include <QPointer>

namespace War3Map::QtCollab {

// 导入文件与条目的互换。一个路径现在的内容＝打开的那份地图里的文件，加上还没保存的导入、移动和删除；
// 保存以后同样的内容换了出处，条目不变。
class AssetSource final : public Collab::SharedSource {
public:
    explicit AssetSource(QtProject::EditorProject& project) : project_(&project) {}
    [[nodiscard]] bool Owns(Collab::ItemKind kind) const noexcept override { return kind == Collab::ItemKind::Asset; }
    [[nodiscard]] Result<std::map<Collab::ItemKey, Collab::ItemValue>> Reset() override;
    [[nodiscard]] std::vector<Collab::SharedState::LocalEdit> Collect() override;
    [[nodiscard]] std::vector<Collab::ItemKey> Skipped() const override { return {skipped_.begin(), skipped_.end()}; }
    [[nodiscard]] std::vector<Collab::ItemKey> Apply(Items items) override;

private:
    struct Files; // 某个修改状态下各路径看得到的文件
    [[nodiscard]] Files Look(const QtProject::AssetState& state) const;
    [[nodiscard]] std::set<Collab::ItemKey> Touched(const QtProject::AssetState& before, const QtProject::AssetState& after) const;

    QPointer<QtProject::EditorProject> project_;
    QtProject::AssetState last_;
    std::string file_; // 上次看的是哪一份地图文件；保存以后会换
    std::map<Collab::ItemKey, Collab::ItemValue> known_; // 房间里动过的路径和它的内容
    std::set<Collab::ItemKey> skipped_; // 太大或读不出来，只留在本机
};

} // namespace War3Map::QtCollab
