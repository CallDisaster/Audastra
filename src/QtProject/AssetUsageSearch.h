#pragma once

#include "EditorProject.h"

#include "War3MapCore/Services/ProjectReferenceIndex.h"
#include "War3MapCore/Services/ResourcePathMatch.h"

#include <QString>
#include <QStringList>

#include <cstddef>
#include <optional>
#include <vector>

namespace War3Map::QtProject {

// 找一个资源用在哪。触发器、变量、物体、声音、地图设置建好就查完了；图里别的文件（模型里的贴图、脚本、界面描述）
// 要一个个读，由界面用 Step 分次推进，图再大也能随时关掉窗口。工程要活得比它久。
class AssetUsageSearch {
public:
    AssetUsageSearch(const EditorProject& project, const QString& path);

    // 看下一个文件，全看完了返回 false。地图脚本是照触发器生成的，触发器里没找到时才看它。
    bool Step();
    [[nodiscard]] bool Finished() const { return next_ >= files_.size(); }
    [[nodiscard]] std::size_t FilesLeft() const { return files_.size() - next_; }

    [[nodiscard]] const std::vector<Services::Usage>& Usages() const { return usages_; }
    // 游戏跟着另一个文件去找它（暂停图标跟着按钮图标，肖像跟着模型）：那个文件的名字和用到那个文件的地方，看文件时也会添。
    [[nodiscard]] QString Companion() const { return companion_ ? QString::fromStdString(companion_->name) : QString{}; }
    [[nodiscard]] const std::vector<Services::Usage>& CompanionUsages() const { return companionUsages_; }
    // 游戏自带同一路径的文件：图里没写到它，也会代替原来的那个。
    [[nodiscard]] bool ReplacesGameFile() const { return replacesGameFile_; }
    // 读不出来、没有看过的来源。
    [[nodiscard]] const QStringList& Unread() const { return unread_; }
    // 从来不看的文件（.ai）：没有找到用处时，也可能是它们在用。
    [[nodiscard]] const QStringList& Skipped() const { return skipped_; }

private:
    void Look(std::string_view text, const Services::ResourcePathMatcher& path, const QString& file, std::vector<Services::Usage>& usages);

    Services::ResourcePathMatcher matcher_;
    std::optional<Services::ResourceCompanion> companion_;
    std::vector<Services::ResourceVariation> variations_; // 带编号的模型：可能是哪个模型的第几种变化
    std::vector<EditorProject::AssetFile> files_; // 开头和结尾是地图自己的文件，不一定都有；中间是导入的
    std::size_t next_ = 0;
    std::size_t imported_ = 0; // 导入的文件从这里开始
    std::size_t script_ = 0;   // 地图脚本从这里开始
    std::vector<Services::Usage> usages_;
    std::vector<Services::Usage> companionUsages_;
    QStringList unread_, skipped_;
    bool replacesGameFile_ = false;
};

} // namespace War3Map::QtProject
