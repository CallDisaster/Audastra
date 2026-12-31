// 游戏里会出错的物体：按钮位置超出格子，或者原始物体找不到。存图和测试以前各查一遍，写进错误列表，说清楚是哪几个。
#include "EditorProject.h"

#include "ObjectAppearance.h"
#include "ObjectNames.h"
#include "War3MapCore/Services/ObjectCommands.h"

#include <string>
#include <utility>
#include <vector>

namespace War3Map::QtProject {
namespace {
// 列出前几个，多出来的只写一共有多少。
class Examples {
public:
    void Add(std::string text) {
        if (++total_ > 5) return;
        text_ += (text_.empty() ? "" : "；") + std::move(text);
    }
    [[nodiscard]] bool Empty() const noexcept { return total_ == 0; }
    [[nodiscard]] std::string Text() const {
        return text_ + (total_ > 5 ? "……一共 " + std::to_string(total_) + " 处。" : "。");
    }

private:
    std::string text_;
    std::size_t total_ = 0;
};

std::string Named(const std::string& rawcode, const std::string& name) { return name.empty() || name == rawcode ? rawcode : rawcode + ' ' + name; }
} // namespace

void EditorProject::ReportObjectProblems() {
    using ObjectData::ObjectType;
    if (!standardCatalog_ || !objectFieldSchema_) return; // 物编来源还没读过的，不为这个去读
    Examples buttons, crashing, unusable;
    for (std::size_t index = 0; index < objectDocuments_.size(); ++index) {
        if (!objectDocuments_[index]) continue;
        Services::ObjectCommandContext context;
        context.type = static_cast<ObjectType>(index);
        context.document = objectDocuments_[index].get();
        context.standard = standardCatalog_.get();
        context.schema = objectFieldSchema_.get();
        context.nameMap = mapDocument_.get();
        context.appearance = ProjectObjectAppearance(*this, context.type);
        for (const auto& button : Services::FindCrashingButtons(context))
            buttons.Add(Named(button.object.rawcode, button.name)
                + "（" + (button.kind == ObjectData::ButtonKind::Closed ? "关闭状态，" : button.kind == ObjectData::ButtonKind::Learn ? "学习菜单，" : "")
                + button.position.Text() + "）");
        // 技能和物品在载入地图时就要照着原始物体准备好，找不到就崩溃；别的只是造不出来或者没有效果。
        auto& baseless = context.type == ObjectType::Ability || context.type == ObjectType::Item ? crashing : unusable;
        const auto label = ObjectTypeLabel(context.type).toStdString() + ' ';
        for (const auto& item : Services::FindBaselessObjects(context))
            baseless.Add(label + Named(item.object.rawcode, item.name) + "（原始物体 " + item.base + "）");
        // 原始物体写成了自己的：编辑用的文档里看着像改过的原版物体，只有地图原来的文件里看得出来。
        if (const auto* native = nativeObjectDocuments_[index].get())
            for (const auto& record : native->Objects())
                if (record.parentRawcode == record.key.rawcode && !standardCatalog_->Find(context.type, record.key.rawcode)
                    && objectDocuments_[index]->FindObject(record.key))
                    baseless.Add(label + record.key.rawcode + "（原始物体写的是它自己）");
    }
    std::vector<Diagnostic> found;
    if (!buttons.Empty()) found.push_back({DiagnosticSeverity::Warning, "Object.Buttons", "OBJECT_BUTTON_POSITION_CRASH",
        "这些按钮位置超出了格子，游戏一要显示就会崩溃（比如选中单位时）：" + buttons.Text()
        + "X 只能是 0 到 3、Y 只能是 0 到 2；要藏图标，X 填 0、Y 填 -11，两个一起填。", std::nullopt});
    ReplaceDiagnostics(QStringLiteral("Object.Buttons"), std::move(found));
    found.clear();
    if (!crashing.Empty()) found.push_back({DiagnosticSeverity::Error, "Object.Base", "OBJECT_BASE_MISSING_CRASH",
        "这些技能和物品的原始物体在这个版本的游戏里没有，游戏一进图就会崩溃：" + crashing.Text()
        + "到物体编辑器里删掉它们，或者照一个现有的重新做。", std::nullopt});
    if (!unusable.Empty()) found.push_back({DiagnosticSeverity::Warning, "Object.Base", "OBJECT_BASE_MISSING",
        "这些自定义物体的原始物体在这个版本的游戏里没有，在游戏里用不了：" + unusable.Text(), std::nullopt});
    ReplaceDiagnostics(QStringLiteral("Object.Base"), std::move(found));
}

} // namespace War3Map::QtProject
