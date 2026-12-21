#include "AudastraUiCatalog.h"
#include "GameUiTestSupport.h"
#include "War3MapCore/GameUi/FrameDefinition.h"
#include "War3MapCore/GameUi/FrameLibrary.h"
#include "War3MapCore/GameUi/UiTriggers.h"
#include "War3MapCore/GameUi/UiOrigins.h"
#include "War3MapCore/GameUi/UiStyles.h"
#include "War3MapCore/Jass/JassChecker.h"
#include "War3MapCore/Jass/VJass.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerFeatureText.h"
#include "War3MapCore/Trigger/TriggerGraphEditing.h"
#include "War3MapCore/Trigger/UiCallbackActions.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>

// 界面描述生成的自然 T：用合成的原版签名基础层加仓库里真实的 AudastraUI 函数库，
// 生成文本须整批写进 AudastraUI 类别、导出往返一致，并能写成 WTG/WCT 再读回。
namespace {
using namespace War3Map;
using namespace War3Map::GameUi;
using namespace War3Map::Trigger;

void Require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
std::string First(const std::vector<Diagnostic>& diagnostics) {
    return diagnostics.empty() ? std::string("（无诊断）") : diagnostics.front().code + " " + diagnostics.front().message;
}
bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

struct Fixture {
    AudastraUiTest::Catalog files;
    UiCatalog catalog;
    TriggerDocument doc;

    Fixture() {
        const auto error = files.Load();
        Require(error.empty(), error);
        catalog = std::move(*files.catalog);
        doc = std::move(*files.document);
    }

    Result<TriggerGraphEditReceipt> Apply(const std::string& text) {
        const auto binding = CaptureTriggerGraphBinding(doc, catalog);
        Require(binding.Succeeded(), "capture binding");
        TriggerGraphEditBatch batch{*binding.value, {}};
        batch.operations.emplace_back(GraphApplyFeatureText{std::string(kUiTriggerCategory), text, {}, std::nullopt});
        return ApplyTriggerGraphEditBatch(doc, catalog, batch);
    }
};

UiAnchor Anchor(FramePoint point, UiAnchorTarget target, FramePoint targetPoint, double x = 0.0, double y = 0.0, std::string id = {}) {
    UiAnchor anchor;
    anchor.point = point;
    anchor.target = target;
    anchor.targetId = std::move(id);
    anchor.targetPoint = targetPoint;
    anchor.x = x;
    anchor.y = y;
    return anchor;
}
UiBinding Bind(std::string value, bool perInstance = false) {
    UiBinding binding;
    binding.value = std::move(value);
    binding.perInstance = perInstance;
    return binding;
}

// 读条：进度条 + 名字，一排三个按钮（重复框架），一个“打断”状态和按钮点击事件。
UiDescription CastBar() {
    UiDescription d;
    d.id = "cast";
    d.label = "读条";
    d.values = {UiValue{"progress", "进度", UiValueType::Real, 0, "0", 0.0, 1.0},
        UiValue{"name", "技能名", UiValueType::String, 0, "火球", std::nullopt, std::nullopt},
        UiValue{"charges", "次数", UiValueType::Integer, 3, "0", std::nullopt, std::nullopt},
        UiValue{"shown", "显示", UiValueType::Boolean, 0, "true", std::nullopt, std::nullopt}};

    UiFrame root;
    root.id = "root";
    root.type = UiFrameType::Panel;
    root.anchors = {Anchor(FramePoint::Bottom, UiAnchorTarget::Screen, FramePoint::Bottom, 0.0, 0.12)};
    root.width = 0.3;
    root.height = 0.05;
    root.visible.binding = Bind("shown");

    UiFrame bar;
    bar.id = "bar";
    bar.type = UiFrameType::Bar;
    bar.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Parent, FramePoint::Center)};
    bar.width = 0.28;
    bar.height = 0.012;
    bar.texture = "UI\\Feedback\\XPBar\\human-bigbar-fill.blp";
    bar.background = "UI\\Feedback\\XPBar\\human-xpbar-border.blp";
    bar.value.binding = Bind("progress");

    UiFrame label;
    label.id = "label";
    label.type = UiFrameType::Text;
    label.anchors = {Anchor(FramePoint::Bottom, UiAnchorTarget::Frame, FramePoint::Top, 0.0, 0.004, "bar")};
    label.text = "{name} {progress:1}";
    label.fontHeight = 0.013;
    label.color = {1.0, 0.8, 0.0, 1.0};
    label.justifyH = JustifyH::Left;

    root.children = {bar, label};

    UiFrame slot;
    slot.id = "slot";
    slot.type = UiFrameType::Button;
    slot.anchors = {Anchor(FramePoint::BottomLeft, UiAnchorTarget::Screen, FramePoint::BottomLeft, 0.02, 0.02)};
    slot.width = 0.035;
    slot.height = 0.035;
    slot.texture = "ReplaceableTextures\\CommandButtons\\BTNFireBolt.blp";
    slot.text = "{charges[]}";
    slot.repeat = UiRepeat{3, 0.04, 0.0};

    d.frames = {root, slot};
    d.states = {UiState{"interrupt", "打断", {UiStateOverride{"bar", "UI\\Feedback\\XPBar\\human-bigbar-fill-red.blp", std::nullopt, std::nullopt, std::nullopt},
        UiStateOverride{"label", std::nullopt, std::string("打断"), std::nullopt, std::nullopt}}}};
    d.events = {UiEvent{"slotClick", "slot", UiEventKind::Click}};
    return d;
}

void TestGeneratedText() {
    UiTriggerOptions options;
    options.defaultFont = "Fonts\\dfst-m3u.ttf";
    const auto plan = GenerateUiTriggers(CastBar(), options);
    Require(plan.Succeeded(), "读条生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;

    Require(plan.value->triggers == std::vector<std::string>{"读条 创建 cast_Create", "读条 更新 cast_Update",
        "读条 状态 打断 cast_State_interrupt", "读条 基础状态 cast_BaseState"}, "触发器名与顺序");
    Require(plan.value->variables == std::vector<std::string>{"AUI_cast_root", "AUI_cast_bar", "AUIK_cast_bar_fill", "AUI_cast_label",
        "AUI_cast_slot", "AUIK_cast_slot_text", "AUIK_cast_slot_backdrop", "AUIK_cast_slot_pushed", "AUIV_cast_progress", "AUIV_cast_name", "AUIV_cast_charges", "AUIV_cast_shown", "AUIS_cast", "AUIC_cast", "AUIA_cast",
        "AUIL_cast_root_visible", "AUIL_cast_bar_value", "AUIL_cast_label_text", "AUIL_cast_slot_textf", "AUIL_cast_slot_textf0i"}, "变量名与顺序");
    // 刷新只发变化的值：先和上次发的比，变了才记下并发出去；回到基础状态时状态改过的属性重新发。
    // 只有数值的文字创建时登记格式，刷新只推变了的数值再提交一次；含文字取值的照旧拼成文字比较。
    Require(Contains(text, "    AUIL_cast_slot_textf: integer[3] = 0\n") && Contains(text, "    AUIL_cast_slot_textf0i: integer[3] = 0\n")
            && Contains(text, "OperatorCompareString(" ) && Contains(text, "OperatorNotEqualENE, udg_AUIL_cast_label_text)")
            && Contains(text, "AudastraUIPushText(udg_AUI_cast_label, udg_AUIL_cast_label_text)")
            && Contains(text, "AudastraUIRegisterTextFormat(udg_AUIK_cast_slot_text[GetForLoopIndexA()], \"{0}\")")
            && Contains(text, "OperatorCompareInteger(udg_AUIV_cast_charges[GetForLoopIndexA()], OperatorNotEqual, udg_AUIL_cast_slot_textf0i[GetForLoopIndexA()])")
            && Contains(text, "AudastraUIPushTextIntArg(udg_AUIK_cast_slot_text[GetForLoopIndexA()], 0, udg_AUIL_cast_slot_textf0i[GetForLoopIndexA()])")
            && Contains(text, "AudastraUICommitText(udg_AUIK_cast_slot_text[GetForLoopIndexA()])")
            && !Contains(text, "I2S(udg_AUIV_cast_charges")
            && Contains(text, "OperatorNotEqual, udg_AUIL_cast_bar_value)")
            && Contains(text, "SetVariable(udg_AUIL_cast_bar_value, udg_AUIV_cast_progress)"), "刷新先比较上次发的值：\n" + text);
    const std::size_t base = text.find("读条 基础状态 cast_BaseState");
    Require(base != std::string::npos && text.find("SetVariable(udg_AUIL_cast_label_text, \"AUI:unsent\")", base) != std::string::npos,
        "回到基础状态时重发状态改过的文字：\n" + text);
    Require(Contains(text, "    AUI_cast_slot: AudastraFrame[3] = AudastraFrameNone\n"), "重复框架句柄是数组：\n" + text);
    Require(Contains(text, "    AUIV_cast_name: string = \"火球\"\n") && Contains(text, "    AUIV_cast_charges: integer[3] = 0\n"),
        "数值变量带初值：\n" + text);

    // 创建每 0.2 秒试一次：试满 150 次关掉自己；界面库不可用时等下一次；可用后关掉自己，先加载基础模板，建好记下。
    const std::size_t create = text.find("TriggerRegisterTimerEventPeriodic(0.2)");
    Require(create != std::string::npos, "创建按周期重试：\n" + text);
    const std::string createBody = text.substr(create, text.find("\n触发器 ", create) - create);
    const std::size_t attempt = createBody.find("SetVariable(udg_AUIA_cast, OperatorInt(udg_AUIA_cast, OperatorAdd, 1))");
    const std::size_t limit = createBody.find("OperatorCompareInteger(udg_AUIA_cast, OperatorGreater, 150)\n"
                                              "            then:\n                DisableTrigger(GetTriggeringTrigger())\n                ReturnAction()\n");
    const std::size_t ready = createBody.find("OperatorCompareBoolean(AudastraUIIsReady(), OperatorEqualENE, false)\n"
                                              "            then:\n                ReturnAction()\n");
    const std::size_t once = createBody.find("        DisableTrigger(GetTriggeringTrigger())\n        AudastraUILoadToc(\"AudastraUI\\\\AudastraUI.toc\")");
    const std::size_t created = createBody.find("SetVariable(udg_AUIC_cast, true)");
    Require(attempt < limit && limit < ready && ready < once && once < created && created != std::string::npos, "创建的重试顺序：\n" + createBody);
    // 更新、状态、回到基础状态在界面建好前直接返回。
    std::size_t guards = 0;
    for (std::size_t at = 0; (at = text.find("OperatorCompareBoolean(udg_AUIC_cast, OperatorEqualENE, false)\n"
                                               "            then:\n                ReturnAction()\n", at)) != std::string::npos; ++at) {
        ++guards;
    }
    Require(guards == 3, "更新与状态触发器等界面建好：\n" + text);
    // 进度条是两层普通框架：本身画底图，填充子框架靠左、按比例改宽度；文字锚在兄弟框架；重复按钮在循环里按下标创建、平移并监听。
    Require(Contains(text, "SetVariable(udg_AUI_cast_bar, AudastraUICreateFrame(\"AudastraBar\", udg_AUI_cast_root, 0, ")
            && !Contains(text, "AudastraUICreateSimpleFrame") && !Contains(text, "AudastraUISetValue"),
        "进度条按普通框架创建：\n" + text);
    // 模板子框架创建时找一次记进变量，之后都用变量。
    Require(Contains(text, "SetVariable(udg_AUIK_cast_bar_fill, AudastraUIFindFrame(\"AudastraBarFill\", ")
            && Contains(text, "SetVariable(udg_AUIK_cast_slot_text[GetForLoopIndexA()], AudastraUIFindFrame(\"AudastraButtonText\", OperatorInt(")
            && Contains(text, "    AUIK_cast_slot_text: AudastraFrame[3] = AudastraFrameNone\n"), "子框架记进变量：\n" + text);
    Require(Contains(text, "AudastraUIClearPoints(udg_AUIK_cast_bar_fill)")
            && Contains(text, "AudastraUISetPoint(udg_AUIK_cast_bar_fill, AudastraAnchorTopLeft, udg_AUI_cast_bar, AudastraAnchorTopLeft, 0, 0)")
            && Contains(text, "AudastraUISetPoint(udg_AUIK_cast_bar_fill, AudastraAnchorBottomLeft, udg_AUI_cast_bar, AudastraAnchorBottomLeft, 0, 0)"),
        "填充靠左对齐：\n" + text);
    Require(Contains(text, "AudastraUISetTexture(udg_AUI_cast_bar, \"UI\\\\Feedback\\\\XPBar\\\\human-xpbar-border.blp\", false)")
            && Contains(text, "AudastraUISetTexture(udg_AUIK_cast_bar_fill, \"UI\\\\Feedback\\\\XPBar\\\\human-bigbar-fill-red.blp\", false)"),
        "底图在进度条上，状态换的填充贴图在填充上：\n" + text);
    Require(Contains(text, "AudastraUIPushWidth(udg_AUIK_cast_bar_fill, OperatorReal(RMaxBJ(0, RMinBJ(1, udg_AUIL_cast_bar_value)), OperatorMultiply, 0.28))"),
        "进度按比例改填充宽度，比例夹在 0..1：\n" + text);
    Require(Contains(text, "AudastraUISetPoint(udg_AUI_cast_label, AudastraAnchorBottom, udg_AUI_cast_bar, AudastraAnchorTop, 0, 0.004)"),
        "相对锚点：\n" + text);
    Require(Contains(text, "AudastraUISetAbsPoint(udg_AUI_cast_root, AudastraAnchorBottom, 0.4, 0.12)"), "屏幕锚点换算成屏幕坐标");
    Require(Contains(text, "ForLoopAMultiple(0, 2) {"), "重复框架展开为循环");
    Require(Contains(text, "AudastraUISetAbsPoint(udg_AUI_cast_slot[GetForLoopIndexA()], AudastraAnchorBottomLeft, "
                           "OperatorReal(0.02, OperatorAdd, OperatorReal(I2R(GetForLoopIndexA()), OperatorMultiply, 0.04)), 0.02)"),
        "重复实例按下标平移：\n" + text);
    Require(Contains(text, "AudastraUIWatchFrame(udg_AUI_cast_slot[GetForLoopIndexA()], AudastraFrameEventClick, \"cast.slotClick\", GetForLoopIndexA())"),
        "按钮点击带实例下标");
    Require(Contains(text, "AudastraUISetFont(udg_AUI_cast_label, \"Fonts\\\\dfst-m3u.ttf\", 0.013, 0)")
        && Contains(text, "AudastraUISetColor(udg_AUI_cast_label, 255, 204, 0, 255)")
        && Contains(text, "AudastraUISetTextAlign(udg_AUI_cast_label, AudastraJustifyLeft, AudastraJustifyMiddle)"), "文字样式：\n" + text);
    // 按钮文字在模板子框架上，按实例取自己的格。
    Require(Contains(text, "SetVariable(udg_AUIL_cast_slot_textf0i[GetForLoopIndexA()], udg_AUIV_cast_charges[GetForLoopIndexA()])"),
        "按钮文字绑定：\n" + text);
    // 有状态覆盖的属性只在当前状态不覆盖时刷新。
    Require(Contains(text, "OperatorCompareString(udg_AUIS_cast, OperatorNotEqualENE, \"interrupt\")"), "状态守卫：\n" + text);
    Require(Contains(text, "OperatorString(OperatorString(udg_AUIV_cast_name, \" \"), AudastraUIFormatReal(udg_AUIV_cast_progress, 1))"),
        "文字模板拼接：\n" + text);
    // 显示状态也只在变化时发：-1 没发过，0 隐藏，1 显示。
    Require(Contains(text, "    AUIL_cast_root_visible: integer = -1\n")
            && Contains(text, "OperatorCompareBoolean(udg_AUIV_cast_shown, OperatorEqualENE, true)")
            && Contains(text, "OperatorCompareInteger(udg_AUIL_cast_root_visible, OperatorNotEqual, 1)")
            && Contains(text, "SetVariable(udg_AUIL_cast_root_visible, 1)")
            && Contains(text, "AudastraUIPushShown(udg_AUI_cast_root, true)")
            && Contains(text, "SetVariable(udg_AUIL_cast_root_visible, 0)")
            && Contains(text, "AudastraUIPushShown(udg_AUI_cast_root, false)"), "显示绑定到布尔数值，变化时才发：\n" + text);
}

// 只有数值的文字：创建时登记一次格式，刷新逐个比较数值、只推变了的、推过才提交一次，不在脚本里拼字符串；
// 回到基础状态时从头推一遍。含文字取值或超过 8 个取值的模板照旧拼成文字。
void TestNumericText() {
    UiDescription d;
    d.id = "hud";
    d.label = "状态栏";
    d.values = {UiValue{"hp", "生命", UiValueType::Real, 0, "0", std::nullopt, std::nullopt},
        UiValue{"maxHp", "生命上限", UiValueType::Integer, 0, "100", std::nullopt, std::nullopt},
        UiValue{"name", "名字", UiValueType::String, 0, "", std::nullopt, std::nullopt},
        UiValue{"slots", "格", UiValueType::Real, 9, "0", std::nullopt, std::nullopt}};
    UiFrame life;
    life.id = "life";
    life.type = UiFrameType::Text;
    life.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Screen, FramePoint::Center)};
    life.text = "生命 {hp:1}/{maxHp} {{满}} {hp}";
    UiFrame level = life;
    level.id = "level";
    level.text = "{name} {maxHp:2}";
    UiFrame many = life;
    many.id = "many";
    many.text.clear();
    for (int i = 0; i < 9; ++i) many.text += "{slots[" + std::to_string(i) + "]}";
    d.frames = {life, level, many};
    d.states = {UiState{"dead", "阵亡", {UiStateOverride{"life", std::nullopt, std::string("阵亡"), std::nullopt, std::nullopt}}}};
    UiTriggerOptions options;
    options.defaultFont = "Fonts\\dfst-m3u.ttf";
    const auto plan = GenerateUiTriggers(d, options);
    Require(plan.Succeeded(), "数值文字生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "AudastraUIRegisterTextFormat(udg_AUI_hud_life, \"生命 {0:1}/{1} {{满}} {0}\")")
            && Contains(text, "OperatorCompareReal(udg_AUIV_hud_hp, OperatorNotEqual, udg_AUIL_hud_life_textf0r)")
            && Contains(text, "SetVariable(udg_AUIL_hud_life_textf0r, udg_AUIV_hud_hp)")
            && Contains(text, "AudastraUIPushTextArg(udg_AUI_hud_life, 0, udg_AUIL_hud_life_textf0r)")
            && Contains(text, "OperatorCompareInteger(udg_AUIV_hud_maxHp, OperatorNotEqual, udg_AUIL_hud_life_textf1i)")
            && Contains(text, "AudastraUIPushTextIntArg(udg_AUI_hud_life, 1, udg_AUIL_hud_life_textf1i)")
            && Contains(text, "OperatorCompareInteger(udg_AUIL_hud_life_textf, OperatorEqual, 0)")
            && Contains(text, "OperatorCompareInteger(udg_AUIL_hud_life_textf, OperatorEqual, 2)")
            && Contains(text, "AudastraUICommitText(udg_AUI_hud_life)")
            && !Contains(text, "AudastraUIFormatReal(udg_AUIV_hud_hp"), "数值文字只推数值：\n" + text);
    Require(Contains(text, "AudastraUIFormatInteger(udg_AUIV_hud_maxHp, 2)") && !Contains(text, "AudastraUIRegisterTextFormat(udg_AUI_hud_level")
            && !Contains(text, "AudastraUIRegisterTextFormat(udg_AUI_hud_many") && Contains(text, "AudastraUIFormatReal(udg_AUIV_hud_slots[8], -1)"),
        "含文字或超过 8 个取值照旧拼接：\n" + text);
    const std::size_t base = text.find("状态栏 基础状态 hud_BaseState");
    Require(base != std::string::npos && text.find("SetVariable(udg_AUIL_hud_life_textf, 0)", base) != std::string::npos,
        "回到基础状态时从头推数值文字：\n" + text);
    Fixture f;
    const auto applied = f.Apply(text);
    Require(applied.Succeeded(), "数值文字写进触发器：" + First(applied.diagnostics));
}

// 预览里没写贴图的部分是透明的：游戏里不能留下没设贴图的 BACKDROP（会画成绿块）。
void TestUntexturedFrames() {
    UiDescription d;
    d.id = "plain";
    d.label = "无贴图";
    UiFrame panel;
    panel.id = "panel";
    panel.type = UiFrameType::Backdrop;
    panel.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Screen, FramePoint::Center)};
    panel.width = 0.2;
    panel.height = 0.1;
    UiFrame pick;
    pick.id = "pick";
    pick.type = UiFrameType::Button;
    pick.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Parent, FramePoint::Center)};
    pick.text = "选择";
    UiFrame icon;
    icon.id = "icon";
    icon.type = UiFrameType::Button;
    icon.anchors = {Anchor(FramePoint::TopLeft, UiAnchorTarget::Parent, FramePoint::TopLeft)};
    icon.texture = "ReplaceableTextures\\CommandButtons\\BTNHeal";
    UiFrame bar;
    bar.id = "bar";
    bar.type = UiFrameType::Bar;
    bar.anchors = {Anchor(FramePoint::Bottom, UiAnchorTarget::Parent, FramePoint::Bottom)};
    bar.width = 0.18;
    bar.height = 0.01;
    UiFrame tinted = bar;
    tinted.id = "tinted";
    tinted.texture = "ReplaceableTextures\\TeamColor\\TeamColor00";
    panel.children = {pick, icon, bar, tinted};
    d.frames = {panel};

    const auto plan = GenerateUiTriggers(d, {});
    Require(plan.Succeeded(), "无贴图描述生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "SetVariable(udg_AUI_plain_panel, AudastraUICreateFrame(\"AudastraPanel\", "), "没贴图的底板建成普通框架：\n" + text);
    Require(Contains(text, "SetVariable(udg_AUI_plain_pick, AudastraUICreateFrame(\"AudastraClickButton\", ")
            && Contains(text, "SetVariable(udg_AUIK_plain_pick_text, AudastraUIFindFrame(\"AudastraClickButtonText\", ")
            && Contains(text, "AudastraUISetText(udg_AUIK_plain_pick_text, \"选择\")")
            && !Contains(text, "udg_AUIK_plain_pick_backdrop"),
        "没贴图的按钮是透明点击层，文字在它自己的子框架上：\n" + text);
    Require(Contains(text, "SetVariable(udg_AUI_plain_icon, AudastraUICreateFrame(\"AudastraButton\", ")
            && Contains(text, "AudastraUISetTexture(udg_AUIK_plain_icon_backdrop, ")
            && Contains(text, "AudastraUISetTexture(udg_AUIK_plain_icon_pushed, ")
            && Contains(text, "\"ReplaceableTextures\\\\CommandButtons\\\\BTNHeal.blp\""),
        "有贴图没写按下贴图时按下也用同一张：\n" + text);
    Require(Contains(text, "SetVariable(udg_AUI_plain_bar, AudastraUICreateFrame(\"AudastraBarClear\", ")
            && Contains(text, "SetVariable(udg_AUIK_plain_bar_fill, AudastraUIFindFrame(\"AudastraBarClearFill\", ")
            && Contains(text, "AudastraUIShow(udg_AUIK_plain_bar_fill, false)"),
        "没有底图和填充贴图的进度条不画底层，填充藏起来：\n" + text);
    Require(Contains(text, "AudastraUISetTexture(udg_AUIK_plain_tinted_fill, ")
            && !Contains(text, "AudastraUICreateFrame(\"AudastraBar\", "),
        "有填充贴图的进度条仍然不画底层：\n" + text);

    // 状态里会换贴图的按钮保留底图子框架。
    d.states = {UiState{"lit", "点亮", {UiStateOverride{"pick", "UI\\Widgets\\Glues\\GlueScreen-Button1-BackdropBackground", std::nullopt, std::nullopt, std::nullopt}}}};
    const auto lit = GenerateUiTriggers(d, {});
    Require(lit.Succeeded() && Contains(lit.value->featureText, "SetVariable(udg_AUI_plain_pick, AudastraUICreateFrame(\"AudastraButton\", "),
        "状态里有贴图的按钮用带底图的模板：\n" + (lit.Succeeded() ? lit.value->featureText : First(lit.diagnostics)));
}

// 模型框架：建成 MODEL 模板并设模型（没写扩展名补 .mdx）；取值模板的模型在更新块按变化设；状态换模型、回到基础状态换回。
void TestModelFrames() {
    UiDescription d;
    d.id = "fx";
    d.label = "特效";
    UiValue kind;
    kind.id = "aura";
    kind.type = UiValueType::String;
    kind.defaultValue = "Holy";
    d.values = {kind};
    UiFrame glow;
    glow.id = "glow";
    glow.type = UiFrameType::Model;
    glow.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Screen, FramePoint::Center)};
    glow.width = 0.06;
    glow.height = 0.06;
    glow.model = "Abilities\\Spells\\Other\\TalkToMe\\TalkToMe";
    UiFrame aura = glow;
    aura.id = "aura";
    aura.model = "UI\\Feedback\\{aura}";
    d.frames = {glow, aura};
    UiStateOverride alarm;
    alarm.frame = "glow";
    alarm.model = "Abilities\\Spells\\Human\\Thunderclap\\ThunderClapCaster.mdx";
    d.states = {UiState{"alarm", "警报", {alarm}}};

    const auto plan = GenerateUiTriggers(d, {});
    Require(plan.Succeeded(), "模型描述生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "SetVariable(udg_AUI_fx_glow, AudastraUICreateFrame(\"AudastraModel\", ")
            && Contains(text, "AudastraUISetModel(udg_AUI_fx_glow, \"Abilities\\\\Spells\\\\Other\\\\TalkToMe\\\\TalkToMe.mdx\", 0)"),
        "固定模型创建时设，补 .mdx：\n" + text);
    Require(Contains(text, "AudastraUISetModel(udg_AUI_fx_aura, udg_AUIL_fx_aura_model, 0)")
            && Contains(text, "OperatorNotEqualENE, udg_AUIL_fx_aura_model)"),
        "取值模板的模型在更新块按变化设：\n" + text);
    Require(Contains(text, "AudastraUISetModel(udg_AUI_fx_glow, \"Abilities\\\\Spells\\\\Human\\\\Thunderclap\\\\ThunderClapCaster.mdx\", 0)"),
        "状态换模型：\n" + text);
    Require(Contains(UiTemplateFdfText(), "Frame \"MODEL\" \"AudastraModel\""), "基础模板里有模型框架");

    // 生成的自然 T 走共用写入链：“设置模型”动作可识别、可往返。
    Fixture f;
    const auto applied = f.Apply(text);
    Require(applied.Succeeded(), "模型触发器写进触发器文档：" + First(applied.diagnostics) + "\n" + text);

    // 模型只给模型框架。
    UiDescription wrong = d;
    wrong.states[0].overrides[0].frame = "glow";
    wrong.frames[0].type = UiFrameType::Backdrop;
    Require(!GenerateUiTriggers(wrong, {}).Succeeded(), "给背景写模型拒绝");
}

// 不是按钮的框架登记事件时铺透明点击区；不透明度在创建时设一次（0..1 换算成 0..255）。
void TestHitAreaAndAlpha() {
    UiDescription d;
    d.id = "bag";
    d.label = "背包";
    UiFrame panel;
    panel.id = "panel1";
    panel.type = UiFrameType::Backdrop;
    panel.anchors = {Anchor(FramePoint::Center, UiAnchorTarget::Screen, FramePoint::Center)};
    panel.width = 0.24;
    panel.height = 0.16;
    panel.texture = "UI\\Widgets\\ToolTips\\Human\\human-tooltip-background";
    panel.alpha = 0.5;
    d.frames = {panel};
    d.events = {UiEvent{"open", "panel1", UiEventKind::Click}};
    const auto plan = GenerateUiTriggers(d, {});
    Require(plan.Succeeded(), "背景登记点击事件可生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "AudastraUISetAllPoints(AudastraUICreateFrame(\"AudastraHitArea\", udg_AUI_bag_panel1, 0, ")
            && Contains(text, "), udg_AUI_bag_panel1)"),
        "背景上铺透明点击区：\n" + text);
    Require(Contains(text, "AudastraUIWatchFrame(udg_AUI_bag_panel1, AudastraFrameEventClick"), "事件仍登记在背景本身：\n" + text);
    Require(Contains(text, "AudastraUISetAlpha(udg_AUI_bag_panel1, 128)"), "不透明度 0.5 → 128：\n" + text);
    Require(Contains(UiTemplateFdfText(), "Frame \"GLUETEXTBUTTON\" \"AudastraHitArea\""), "基础模板里有透明点击区");

    // 没有事件的背景不铺点击区。
    d.events.clear();
    const auto quiet = GenerateUiTriggers(d, {});
    Require(quiet.Succeeded() && !Contains(quiet.value->featureText, "AudastraHitArea"), "没有事件不铺点击区");

    Fixture f;
    const auto applied = f.Apply(text);
    Require(applied.Succeeded(), "点击区与不透明度写进触发器文档：" + First(applied.diagnostics) + "\n" + text);
}

// 取值模板的贴图：取值为空（没登记的数组项在脚本里是 null）时发透明贴图、只发一次，与预览里空贴图透明一致；有值时按变化发路径。
void TestTemplatedTextures() {
    UiDescription d;
    d.id = "tal";
    d.label = "天赋";
    UiValue icon;
    icon.id = "icon";
    icon.type = UiValueType::String;
    icon.size = 3;
    d.values = {icon};
    UiFrame cell;
    cell.id = "cell";
    cell.type = UiFrameType::Backdrop;
    cell.anchors = {Anchor(FramePoint::TopLeft, UiAnchorTarget::Screen, FramePoint::TopLeft, 0.02, -0.02)};
    cell.width = 0.03;
    cell.height = 0.03;
    cell.texture = "{icon[]}";
    cell.repeat = UiRepeat{3, 0.035, 0.0};
    d.frames = {cell};

    const auto plan = GenerateUiTriggers(d, {});
    Require(plan.Succeeded(), "取值贴图生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "OperatorCompareInteger(StringLength(udg_AUIV_tal_icon[GetForLoopIndexA()]), OperatorGreater, 0)")
            && Contains(text, "OperatorCompareString(udg_AUIV_tal_icon[GetForLoopIndexA()], OperatorNotEqualENE, udg_AUIL_tal_cell_texture[GetForLoopIndexA()])")
            && Contains(text, "OperatorCompareString(udg_AUIL_tal_cell_texture[GetForLoopIndexA()], OperatorNotEqualENE, \"\")")
            && Contains(text, "SetVariable(udg_AUIL_tal_cell_texture[GetForLoopIndexA()], \"\")")
            && Contains(text, "\"UI\\\\Widgets\\\\EscMenu\\\\Human\\\\blank-background.blp\")")
            && !Contains(text, "OperatorCompareString(udg_AUIV_tal_icon[GetForLoopIndexA()], OperatorNotEqualENE, \"\")"),
        "空取值发透明贴图，按长度判断空值：\n" + text);
    Fixture f;
    const auto applied = f.Apply(text);
    Require(applied.Succeeded(), "取值贴图写进触发器：" + First(applied.diagnostics) + "\n" + text);
}

// 一次执行的指令上限只够一百多个界面库调用：调用多时按块分开运行，重复框架每个实例单独运行。
void TestThreadedCreation() {
    UiDescription d;
    d.id = "many";
    d.label = "多格";
    UiFrame slot;
    slot.id = "slot";
    slot.type = UiFrameType::Backdrop;
    slot.texture = "UI\\Widgets\\ToolTips\\Human\\human-tooltip-background";
    slot.anchors = {Anchor(FramePoint::TopLeft, UiAnchorTarget::Screen, FramePoint::TopLeft)};
    slot.width = 0.12;
    slot.height = 0.04;
    slot.repeat = UiRepeat{5, 0.0, -0.044};
    for (int i = 0; i < 10; ++i) {
        UiFrame label;
        label.id = "label" + std::to_string(i);
        label.type = UiFrameType::Text;
        label.anchors = {Anchor(FramePoint::TopLeft, UiAnchorTarget::Parent, FramePoint::TopLeft)};
        label.text = "名字";
        slot.children.push_back(label);
    }
    d.frames = {slot};

    const auto plan = GenerateUiTriggers(d, {});
    Require(plan.Succeeded(), "多格描述生成：" + First(plan.diagnostics));
    const auto& triggers = plan.value->triggers;
    const auto build = UiTriggerName(d, "建框架 1", "Build1");
    const auto layout = UiTriggerName(d, "布局 1", "Layout1");
    Require(std::find(triggers.begin(), triggers.end(), build) != triggers.end()
            && std::find(triggers.begin(), triggers.end(), layout) != triggers.end(),
        "调用多时建框架和布局分块：\n" + plan.value->featureText);
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "ConditionalTriggerExecute(`" + build + "`)") && Contains(text, "ConditionalTriggerExecute(`" + layout + "`)"),
        "创建触发器按格运行分块：\n" + text);

    d.frames.front().repeat.reset();
    d.frames.front().children.resize(2);
    const auto small = GenerateUiTriggers(d, {});
    Require(small.Succeeded() && !Contains(small.value->featureText, "_Build1")
            && !Contains(small.value->featureText, "ConditionalTriggerExecute"),
        "调用少时照旧写在一个创建触发器里：\n" + (small.Succeeded() ? small.value->featureText : First(small.diagnostics)));
}

void TestOriginalAdjustments() {
    UiDescription d; d.id = "originals"; d.label = "原版布局";
    UiOriginAdjustment resources; resources.name = "resourcebarframe"; resources.visible = false;
    UiOriginAdjustment minimap; minimap.name = "Minimap";
    minimap.position = UiAnchor{FramePoint::TopRight, UiAnchorTarget::Screen, {}, FramePoint::TopRight, -.01, -.02};
    UiOriginAdjustment portrait; portrait.name = "Portrait"; portrait.scale = 1.2;
    portrait.position = UiAnchor{FramePoint::BottomLeft, UiAnchorTarget::Screen, {}, FramePoint::BottomLeft, .2075, .030625};
    d.origins = {resources, minimap, portrait};
    const auto plan = GenerateUiTriggers(d);
    Require(plan.Succeeded(), "原版调整生成：" + First(plan.diagnostics));
    const auto& text = plan.value->featureText;
    Require(Contains(text, "AudastraUISetOriginalVisible(\"resourcebarframe\", false)") &&
        Contains(text, "AudastraUISetOriginalPosition(\"Minimap\", AudastraAnchorTopRight, 0.79, 0.58)") &&
        Contains(text, "AudastraUISetOriginalScale(\"Portrait\", 1.2)") && Contains(text, "udg_AUI_OA_originals"),
        "稳定名字、屏幕坐标与独立轮询预算写入普通动作");
    Require(text.find("AudastraUISetOriginalPosition(\"Portrait\"") < text.find("AudastraUISetOriginalScale(\"Portrait\""),
        "显式定位先于缩放，避免原版锚点偏移被缩放");
    Fixture fixture;
    Require(fixture.Apply(text).Succeeded(), "原版调整走共用自然T入口");
    const auto wire = WtgWctCodec{}.Serialize(fixture.doc, fixture.catalog);
    Require(wire.Succeeded() && WtgWctCodec{}.Parse(wire.value->wtg, wire.value->wct, fixture.catalog).Succeeded(), "原版调整WTG/WCT回读");
    d.origins = {portrait}; d.origins.front().position.reset();
    Require(!GenerateUiTriggers(d).Succeeded() && Contains(First(GenerateUiTriggers(d).diagnostics), "显式位置"), "需要定位的缩放拒绝无位置输入");
    minimap.scale = 1.2; d.origins = {minimap};
    const auto refused = GenerateUiTriggers(d);
    Require(!refused.Succeeded() && Contains(First(refused.diagnostics), "缩放"), "未通过的属性生成前拒绝，并定位到属性");
    UiOriginAdjustment chat; chat.name = "ChatMessage"; chat.visible = false; d.origins = {chat};
    Require(!GenerateUiTriggers(d).Succeeded(), "消息框未通过验收不能生成");
}

void TestAppliedThroughSharedChain() {
    Fixture f;
    UiTriggerOptions options;
    options.defaultFont = "Fonts\\dfst-m3u.ttf";
    const auto plan = GenerateUiTriggers(CastBar(), options);
    Require(plan.Succeeded(), "生成：" + First(plan.diagnostics));
    const auto applied = f.Apply(plan.value->featureText);
    Require(applied.Succeeded(), "生成的自然 T 写进触发器文档：" + First(applied.diagnostics) + "\n" + plan.value->featureText);

    const auto category = std::find_if(f.doc.categories.begin(), f.doc.categories.end(),
        [](const auto& row) { return row.name.text == kUiTriggerCategory; });
    Require(category != f.doc.categories.end(), "AudastraUI 类别已建立");
    // 写入会换掉整份文档，类别按编号记住。
    const auto categoryId = category->categoryId;
    std::vector<std::string> names;
    for (const auto& trigger : f.doc.triggers) {
        if (trigger.categoryId == categoryId) names.push_back(trigger.name.text);
    }
    Require(names == plan.value->triggers, "四个触发器都在 AudastraUI 类别里");
    const auto slot = std::find_if(f.doc.variables.begin(), f.doc.variables.end(), [](const auto& row) { return row.name.text == "AUI_cast_slot"; });
    Require(slot != f.doc.variables.end() && slot->typeName.text == "AudastraFrame" && slot->isArray != 0 && slot->size == 3, "框架数组变量");

    const auto exported = RenderFeatureText(f.doc, f.catalog, categoryId);
    Require(exported.Succeeded(), "导出功能写法：" + First(exported.diagnostics));
    const auto again = f.Apply(*exported.value);
    Require(again.Succeeded(), "导出文本写回：" + First(again.diagnostics));
    const auto reexported = RenderFeatureText(f.doc, f.catalog, categoryId);
    Require(reexported.Succeeded() && *reexported.value == *exported.value, "导出往返一致");

    // 重新生成整批替换同名触发器，不重复建。
    const auto regenerated = f.Apply(plan.value->featureText);
    Require(regenerated.Succeeded(), "重新生成：" + First(regenerated.diagnostics));
    Require(std::count_if(f.doc.triggers.begin(), f.doc.triggers.end(), [&](const auto& row) { return row.categoryId == categoryId; }) == 4,
        "重新生成覆盖原触发器");

    const auto encoded = WtgWctCodec{}.Serialize(f.doc, f.catalog);
    Require(encoded.Succeeded(), "写成 WTG/WCT：" + First(encoded.diagnostics));
    const auto parsed = WtgWctCodec{}.Parse(encoded.value->wtg, encoded.value->wct, f.catalog);
    Require(parsed.Succeeded(), "WTG/WCT 读回：" + First(parsed.diagnostics));
    const auto readback = std::find_if(parsed.value->categories.begin(), parsed.value->categories.end(),
        [](const auto& row) { return row.name.text == kUiTriggerCategory; });
    Require(readback != parsed.value->categories.end(), "读回的类别");
    const auto final = RenderFeatureText(*parsed.value, f.catalog, readback->categoryId);
    Require(final.Succeeded() && *final.value == *exported.value, "编码往返后导出不变：\n" + (final.Succeeded() ? *final.value : First(final.diagnostics)));
}

void TestRefusalsAndTemplates() {
    // 锚在游戏代码区域：按 1.27a 的固定位置换成屏幕坐标，重复框架照样按下标平移；每处一条警告。
    UiDescription d = CastBar();
    d.frames[0].anchors = {Anchor(FramePoint::Bottom, UiAnchorTarget::GameArea, FramePoint::Top, 0.0, 0.01, "CommandBar")};
    d.frames[1].anchors = {Anchor(FramePoint::BottomLeft, UiAnchorTarget::GameArea, FramePoint::TopLeft, 0.0, 0.0, "Minimap")};
    UiTriggerOptions withFont;
    withFont.defaultFont = "Fonts\\dfst-m3u.ttf";
    const auto fixed = GenerateUiTriggers(d, withFont);
    Require(fixed.Succeeded(), "锚在游戏代码区域：" + First(fixed.diagnostics));
    Require(std::count_if(fixed.diagnostics.begin(), fixed.diagnostics.end(), [](const auto& item) {
                return item.code == "AUI_TRIGGER_AREA_FIXED" && item.severity == DiagnosticSeverity::Warning
                    && Contains(item.message, "1.27a");
            }) == 2,
        "锚在游戏代码区域的框架各提示一次：" + First(fixed.diagnostics));
    // 命令面板右下角离屏幕右边 0.007375、离底 0.002，宽 0.1745、高 0.129：上边中点 (0.705375, 0.131)。
    Require(Contains(fixed.value->featureText, "AudastraUISetAbsPoint(udg_AUI_cast_root, AudastraAnchorBottom, 0.705375, 0.141)"),
        "命令面板上边中点再往上 0.01");
    // 小地图左上角 (0.009375, 0.145)。
    Require(Contains(fixed.value->featureText, "AudastraUISetAbsPoint(udg_AUI_cast_slot[GetForLoopIndexA()], AudastraAnchorBottomLeft, "
                                               "OperatorReal(0.009375, OperatorAdd, OperatorReal(I2R(GetForLoopIndexA()), OperatorMultiply, 0.04)), 0.145)"),
        "小地图左上角，重复按钮逐个右移");
    Require(!Contains(fixed.value->featureText, "Minimap") && !Contains(fixed.value->featureText, "CommandBar"),
        "不引用游戏代码区域的框架");

    // 生成不了的部分每处都列出并整体失败：两个框架改了字号，却没有游戏默认字体的路径，不猜字体。
    UiDescription twoFonts = CastBar();
    twoFonts.frames[1].fontHeight = 0.02;
    const auto refused = GenerateUiTriggers(twoFonts);
    Require(!refused.Succeeded() && refused.diagnostics.size() == 2
            && std::all_of(refused.diagnostics.begin(), refused.diagnostics.end(),
                [](const auto& item) { return item.code == "AUI_TRIGGER_UNSUPPORTED" && Contains(item.message, "默认字体"); }),
        "不支持的部分全部列出：" + First(refused.diagnostics));
    // 描述本身不合法时返回描述检查的诊断。
    UiDescription nested = CastBar();
    UiFrame inner;
    inner.id = "inner";
    inner.repeat = UiRepeat{2, 0.0, 0.01};
    nested.frames[1].children = {inner};
    const auto invalid = GenerateUiTriggers(nested, withFont);
    Require(!invalid.Succeeded() && invalid.diagnostics.front().code == "AUI_REPEAT_NESTED", "嵌套重复由描述检查拒绝");

    // 基础模板文件可解析，并提供生成的触发器用到的全部模板与子框架。
    const auto fdf = ParseFdf(UiTemplateFdfText(), std::string(kUiTemplateFdfMember));
    Require(fdf.Succeeded(), "基础模板解析：" + First(fdf.diagnostics));
    FrameLibrary library;
    library.AddParsed(*fdf.value, "map");
    for (const auto* name : {"AudastraPanel", "AudastraBackdrop", "AudastraText", "AudastraBar", "AudastraBarClear", "AudastraButton",
             "AudastraClickButton", "AudastraHitArea"}) {
        Require(library.FindTemplate(name).has_value(), std::string("基础模板 ") + name);
    }
    Require(ParseToc(UiTemplateTocText())
            == std::vector<std::string>{"UI\\FrameDef\\UI\\EscMenuTemplates.fdf", std::string(kUiTemplateFdfMember)},
        "基础 toc 先列出 Esc 菜单模板文件，再列基础 fdf");

    // 模板框架按目录里的框架类型决定创建方式；目录里没有时按普通框架创建并警告。
    const auto simple = ParseFdf("Frame \"SIMPLEFRAME\" \"MapSimple\" {\r\n}\r\nFrame \"BACKDROP\" \"MapBackdrop\" {\r\n}\r\n", "map.fdf");
    Require(simple.Succeeded(), "地图模板解析");
    library.AddParsed(*simple.value, "map");
    UiDescription templated;
    templated.id = "tpl";
    UiFrame a;
    a.id = "a";
    a.type = UiFrameType::Template;
    a.templateName = "MapSimple";
    UiFrame b = a;
    b.id = "b";
    b.templateName = "MapBackdrop";
    UiFrame c = a;
    c.id = "c";
    c.templateName = "Missing";
    templated.frames = {a, b, c};
    UiTriggerOptions options;
    options.library = &library;
    options.tocFiles = {"UI\\MapUi.toc"};
    const auto plan = GenerateUiTriggers(templated, options);
    Require(plan.Succeeded(), "模板框架生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "AudastraUICreateSimpleFrame(\"MapSimple\", AudastraUIGameUI(), ")
            && Contains(text, "AudastraUICreateFrame(\"MapBackdrop\", AudastraUIGameUI(), 0, ")
            && Contains(text, "AudastraUICreateFrame(\"Missing\", AudastraUIGameUI(), 0, ")
            && Contains(text, "AudastraUILoadToc(\"UI\\\\MapUi.toc\")"),
        "模板创建方式：\n" + text);
    Require(plan.diagnostics.size() == 1 && plan.diagnostics.front().code == "AUI_TRIGGER_TEMPLATE_UNKNOWN", "缺模板只警告一次");
    Require(plan.value->triggers.size() == 2, "无状态时只有创建与更新");

    // 只被别的界面文件引用的模板在游戏里建不出来：生成时警告；生成的目录自己会列出 Esc 菜单模板文件，那里的可以。
    {
        const auto reader = Testing::MemoryReader({{"ui\\game.toc", "UI\\Main.fdf\r\n"},
            {"ui\\main.fdf", "IncludeFile \"UI\\Shared.fdf\",\r\nIncludeFile \"UI\\FrameDef\\UI\\EscMenuTemplates.fdf\",\r\n"
                             "Frame \"BACKDROP\" \"MainBack\" {\r\n}\r\n"},
            {"ui\\shared.fdf", "Frame \"BACKDROP\" \"SharedBack\" {\r\n}\r\n"},
            {"ui\\framedef\\ui\\escmenutemplates.fdf", "Frame \"BACKDROP\" \"EscBack\" {\r\n}\r\n"}});
        FrameLibrary included;
        included.LoadToc(reader, "UI\\Game.toc", "game");
        Require(UiTemplateCreatable(included, "mainback") && UiTemplateCreatable(included, "EscBack")
                && !UiTemplateCreatable(included, "SharedBack") && !UiTemplateCreatable(included, "Missing"),
            "按名字能不能创建");
        UiDescription d;
        d.id = "inc";
        UiFrame shared = b;
        shared.id = "shared";
        shared.templateName = "SharedBack";
        UiFrame esc = b;
        esc.id = "esc";
        esc.templateName = "EscBack";
        d.frames = {shared, esc};
        UiTriggerOptions includedOptions;
        includedOptions.library = &included;
        const auto includedPlan = GenerateUiTriggers(d, includedOptions);
        Require(includedPlan.Succeeded() && includedPlan.diagnostics.size() == 1
                && includedPlan.diagnostics.front().code == "AUI_TRIGGER_TEMPLATE_NOT_CREATABLE"
                && Contains(includedPlan.diagnostics.front().message, "SharedBack"),
            "建不出来的模板警告一次：" + First(includedPlan.diagnostics));
    }

    // Simple 模板不能挂在普通框架下：改挂游戏界面根并警告；它的普通子框架也不能挂它，改挂最近的普通祖先。
    UiDescription nestedSimple;
    nestedSimple.id = "nest";
    UiFrame panel;
    panel.id = "panel";
    panel.type = UiFrameType::Panel;
    UiFrame simpleInner = a;
    simpleInner.id = "inner";
    UiFrame classicChild = b;
    classicChild.id = "classicChild";
    simpleInner.children = {classicChild};
    panel.children = {simpleInner};
    nestedSimple.frames = {panel};
    const auto nestedPlan = GenerateUiTriggers(nestedSimple, options);
    Require(nestedPlan.Succeeded(), "Simple 模板在普通框架下：" + First(nestedPlan.diagnostics));
    Require(Contains(nestedPlan.value->featureText, "SetVariable(udg_AUI_nest_inner, AudastraUICreateSimpleFrame(\"MapSimple\", AudastraUIGameUI(), ")
            && Contains(nestedPlan.value->featureText, "AudastraUICreateFrame(\"MapBackdrop\", udg_AUI_nest_panel, 0, ")
            && !Contains(nestedPlan.value->featureText, ", udg_AUI_nest_inner, 0, "),
        "Simple 模板挂游戏界面根，它的普通子框架挂回普通祖先：\n" + nestedPlan.value->featureText);
    Require(nestedPlan.diagnostics.size() == 2 && nestedPlan.diagnostics[0].code == "AUI_TRIGGER_SIMPLE_PARENT"
            && Contains(nestedPlan.diagnostics[0].message, "panel") && nestedPlan.diagnostics[1].code == "AUI_TRIGGER_CLASSIC_UNDER_SIMPLE"
            && Contains(nestedPlan.diagnostics[1].message, "classicChild") && Contains(nestedPlan.diagnostics[1].message, "普通框架 panel"),
        "两处改挂都要警告：" + First(nestedPlan.diagnostics));

    // 进度条按宽度显示进度，没写宽度时拒绝生成。
    UiDescription noWidth = CastBar();
    noWidth.frames[0].children[0].width.reset();
    const auto widthless = GenerateUiTriggers(noWidth, withFont);
    Require(!widthless.Succeeded() && std::count_if(widthless.diagnostics.begin(), widthless.diagnostics.end(),
                [](const auto& item) { return item.code == "AUI_TRIGGER_UNSUPPORTED" && Contains(item.message, "宽度"); }) == 1,
        "进度条没写宽度只报一次：" + First(widthless.diagnostics));
}

// 原版样式与模板文字：按钮的文字写进 ButtonText 子框架（沿 INHERITS 查找），文字模板写进自身；不能写文字的模板拒绝。
void TestStylesAndTemplateText() {
    const auto fdf = ParseFdf(
        "Frame \"GLUETEXTBUTTON\" \"BaseButton\" {\r\n    Width 0.1,\r\n    Height 0.03,\r\n}\r\n"
        "Frame \"GLUETEXTBUTTON\" \"DialogButton\" INHERITS WITHCHILDREN \"BaseButton\" {\r\n    ButtonText \"DialogButtonText\",\r\n"
        "    Frame \"TEXT\" \"DialogButtonText\" {\r\n        Text \"\",\r\n    }\r\n}\r\n"
        "Frame \"GLUETEXTBUTTON\" \"WideButton\" INHERITS WITHCHILDREN \"DialogButton\" {\r\n}\r\n"
        "Frame \"TEXT\" \"TitleText\" {\r\n}\r\n"
        "Frame \"BACKDROP\" \"PlainBack\" {\r\n}\r\n",
        "styles.fdf");
    Require(fdf.Succeeded(), "样式模板解析：" + First(fdf.diagnostics));
    FrameLibrary library;
    library.AddParsed(*fdf.value, "game");
    Require(UiTemplateTextTarget(library, "DialogButton") == std::optional<std::string>("DialogButtonText"), "按钮的文字子框架");
    Require(UiTemplateTextTarget(library, "WideButton") == std::optional<std::string>("DialogButtonText"), "沿 INHERITS 找到文字子框架");
    Require(UiTemplateTextTarget(library, "TitleText") == std::optional<std::string>(""), "文字模板写自身");
    Require(!UiTemplateTextTarget(library, "PlainBack") && !UiTemplateTextTarget(library, "BaseButton")
            && !UiTemplateTextTarget(library, "Missing"),
        "不能写文字的模板");

    // 样式表：编号唯一、前缀可作控件编号、默认框架合法。
    std::set<std::string_view> ids;
    for (const auto& style : UiStyles()) {
        Require(ids.insert(style.id).second && FindUiStyle(style.id) == &style, "样式编号唯一");
        const UiFrame frame = StyleUiFrame(style, std::string(style.prefix) + "1");
        Require(IsValidUiId(frame.id) && frame.type == UiFrameType::Template && frame.templateName == style.templateName, "样式默认框架");
    }

    UiDescription d;
    d.id = "dlg";
    UiFrame ok;
    ok.id = "ok";
    ok.type = UiFrameType::Template;
    ok.templateName = "DialogButton";
    ok.anchors = {UiAnchor{}};
    ok.text = "确定";
    UiFrame title = ok;
    title.id = "title";
    title.templateName = "TitleText";
    title.text = "标题";
    d.frames = {ok, title};
    UiTriggerOptions options;
    options.library = &library;
    const auto plan = GenerateUiTriggers(d, options);
    Require(plan.Succeeded(), "模板文字可生成：" + First(plan.diagnostics));
    const std::string& text = plan.value->featureText;
    Require(Contains(text, "AudastraUIFindFrame(\"DialogButtonText\", ") && Contains(text, "AudastraUISetText(udg_AUIK_dlg_ok_text, \"确定\")")
            && Contains(text, "AudastraUISetText(udg_AUI_dlg_title, \"标题\")"),
        "按钮文字写进子框架、文字模板写自身：\n" + text);
    Fixture f;
    Require(f.Apply(text).Succeeded(), "模板文字写进触发器文档");

    d.frames[0].templateName = "PlainBack";
    const auto refused = GenerateUiTriggers(d, options);
    Require(!refused.Succeeded() && Contains(First(refused.diagnostics), "不能显示文字"), "不能写文字的模板拒绝：" + First(refused.diagnostics));
}

// 脚本部分与函数库定义一一对应：cfg 列出全部函数，.j 的参数个数与类型同定义（事件前补触发器），
// 并能经 vJass 翻译与 JASS 检查。
void TestScriptLibrary() {
    Fixture f;
    const std::filesystem::path jass = AUDASTRA_UI_LIBRARY_DIR "/AudastraUI/jass";
    std::ifstream cfgStream(jass / "AudastraUI.cfg", std::ios::binary);
    std::vector<std::string> listed;
    for (std::string line; std::getline(cfgStream, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) listed.push_back(line);
    }
    std::ifstream scriptStream(jass / "AudastraUI.j", std::ios::binary);
    const std::string script((std::istreambuf_iterator<char>(scriptStream)), std::istreambuf_iterator<char>());
    Require(!listed.empty() && !script.empty(), "读入 AudastraUI.cfg 与 AudastraUI.j");

    std::map<std::string, std::vector<std::string>> declared;
    for (const auto& declaration : ScanUiJassDeclarations(script, jass / "AudastraUI.j")) declared[declaration.name] = declaration.parameterTypes;
    const auto jassType = [](const std::string& type) { return type.starts_with("Audastra") ? std::string("integer") : type; };
    std::vector<std::string> defined;
    for (const auto kind : {UiDefinitionKind::Event, UiDefinitionKind::Action, UiDefinitionKind::Call}) {
        for (const auto* definition : f.catalog.Definitions(kind)) {
            if (definition->Active().layer != "AudastraUI") continue;
            defined.push_back(definition->name);
            std::vector<std::string> expected;
            if (kind == UiDefinitionKind::Event) expected.push_back("trigger");
            for (const auto& argument : definition->Active().arguments) expected.push_back(jassType(argument.type));
            const auto found = declared.find(definition->name);
            Require(found != declared.end(), "脚本里缺少 " + definition->name);
            Require(found->second == expected, "参数与定义不符：" + definition->name);
        }
    }
    std::sort(defined.begin(), defined.end());
    std::sort(listed.begin(), listed.end());
    Require(defined == listed, "cfg 与函数库定义列出同一组函数");

    // 注入文件 = JAPI 客户端库 + 界面库；这里只声明两者用到的原版类型与 native。
    constexpr std::string_view common =
        "type agent extends handle\ntype trigger extends agent\ntype timer extends agent\ntype player extends agent\n"
        "type widget extends agent\ntype unit extends widget\n"
        "type triggeraction extends handle\n"
        "native GetHandleId takes handle h returns integer\n"
        "type hashtable extends agent\nnative InitHashtable takes nothing returns hashtable\n"
        "native SaveReal takes hashtable table, integer parentKey, integer childKey, real value returns nothing\n"
        "native SaveStr takes hashtable table, integer parentKey, integer childKey, string value returns boolean\n"
        "native SaveBoolean takes hashtable table, integer parentKey, integer childKey, boolean value returns nothing\n"
        "native SaveInteger takes hashtable table, integer parentKey, integer childKey, integer value returns nothing\n"
        "native LoadInteger takes hashtable table, integer parentKey, integer childKey returns integer\n"
        "native LoadReal takes hashtable table, integer parentKey, integer childKey returns real\n"
        "native LoadStr takes hashtable table, integer parentKey, integer childKey returns string\n"
        "native FlushChildHashtable takes hashtable table, integer parentKey returns nothing\n"
        "native R2SW takes real r, integer width, integer precision returns string\n"
        "native SubString takes string source, integer start, integer end returns string\n"
        "native StringLength takes string s returns integer\n"
        "native I2S takes integer i returns string\nnative S2I takes string s returns integer\n"
        "native S2R takes string s returns real\nnative GetLocalizedString takes string source returns string\n"
        "native CreateTrigger takes nothing returns trigger\nnative DestroyTrigger takes trigger whichTrigger returns nothing\n"
        "native TriggerAddAction takes trigger whichTrigger, code actionFunc returns triggeraction\n"
        "native TriggerExecute takes trigger whichTrigger returns nothing\n"
        "native TriggerEvaluate takes trigger whichTrigger returns boolean\n"
        "native IsTriggerEnabled takes trigger whichTrigger returns boolean\n"
        "native CreateTimer takes nothing returns timer\nnative PauseTimer takes timer whichTimer returns nothing\n"
        "native TimerStart takes timer whichTimer, real timeout, boolean periodic, code handlerFunc returns nothing\n"
        "native DestroyTimer takes timer whichTimer returns nothing\nnative ExecuteFunc takes string funcName returns nothing\nnative GetLocalPlayer takes nothing returns player\n"
        "native DisplayTimedTextToPlayer takes player toPlayer, real x, real y, real duration, string message returns nothing\n";
    Require(script.starts_with("library AudastraJapi\n") && script.find("library AudastraUI requires AudastraJapi") != std::string::npos,
        "注入文件里 JAPI 客户端库在界面库前面");
    Jass::VJassOptions options;
    options.baseScripts = {Jass::JassSource{"common.j", common}};
    const auto translated = Jass::TranslateVJass(script, "AudastraUI.j", options);
    Require(translated.Succeeded() && translated.unsupported.empty(), "vJass 翻译：" + First(translated.diagnostics) + translated.unsupported);
    const std::array<Jass::JassSource, 2> sources{Jass::JassSource{"common.j", common}, Jass::JassSource{"AudastraUI.j", translated.text}};
    const auto checked = Jass::CheckJass(sources);
    Require(checked.Succeeded() && checked.completed && checked.semanticChecked, "JASS 检查：" + First(checked.diagnostics));
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    try {
        TestGeneratedText();
        TestNumericText();
        TestUntexturedFrames();
        TestThreadedCreation();
        TestAppliedThroughSharedChain();
        TestOriginalAdjustments();
        TestRefusalsAndTemplates();
        TestScriptLibrary();
        TestModelFrames();
        TestHitAreaAndAlpha();
        TestStylesAndTemplateText();
        TestTemplatedTextures();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "game ui trigger tests passed\n";
    return 0;
}
