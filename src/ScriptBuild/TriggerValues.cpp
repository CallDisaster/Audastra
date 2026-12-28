#include "TriggerEmitter.h"

#include "ScriptNames.h"

#include "War3MapCore/Jass/AsciiNames.h"
#include "War3MapCore/Script/MapScript.h"
#include "War3MapCore/Text/TextUtil.h"
#include "War3MapCore/Trigger/TriggerReal.h"

namespace War3Map::Script::detail {
namespace {

// 预生成全局变量（gg_*）前缀与其 JASS 类型；名称部分按对象名规则转换。
struct GeneratedPrefix {
    std::string_view prefix;
    std::string_view type;
    bool convert;
};

constexpr GeneratedPrefix kGenerated[] = {
    {"gg_trg_", "trigger", true}, {"gg_rct_", "rect", true}, {"gg_snd_", "sound", true},
    {"gg_cam_", "camerasetup", true}, {"gg_unit_", "unit", false}, {"gg_item_", "item", false},
    {"gg_dest_", "destructable", false},
};

} // namespace

std::string TriggerEmitter::Capture(const std::function<void()>& put) {
    const std::size_t start = out_.Size();
    put();
    std::string text = out_.Cut(start);
    // 在行首取值时会带上缩进。
    const auto first = text.find_first_not_of(" \t");
    const auto last = text.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

std::string TriggerEmitter::ArgValue(const Eca& eca, std::size_t index) const {
    const auto* argument = ArgAt(eca, index);
    return argument == nullptr ? std::string{} : argument->value.text;
}

std::string TriggerEmitter::VariableName(std::string_view value) const {
    if (const auto found = triggerSymbols_.find(std::string(value)); found != triggerSymbols_.end()) {
        // 每个触发器各报一次：要改正的是引用所在的触发器。
        const std::string key = (trigger_ ? std::to_string(trigger_->id) : std::string()) + '\n' + found->first;
        if (found->second.legacy && legacyWarned_.insert(key).second) {
            Warn("TRIGGER_SYMBOL_LEGACY", "触发器引用 " + found->first + " 是旧版本编辑器的写法，本编辑器照常生成为 "
                + found->second.symbol + "；但 WE/YDWE 打开后保存会生成不出对应声明。在触发器的右键菜单选“改正旧版触发器引用”，或把它的自然 T 原样写回一次即可改正。");
        }
        return found->second.symbol;
    }
    for (const auto& generated : kGenerated) {
        if (value.rfind(generated.prefix, 0) == 0) {
            return generated.convert
                ? std::string(generated.prefix) + ConvertObjectName(value.substr(generated.prefix.size()))
                : std::string(value);
        }
    }
    return "udg_" + Jass::ScriptName(value);
}

std::string TriggerEmitter::VariableType(std::string_view value) const {
    for (const auto& generated : kGenerated) {
        if (value.rfind(generated.prefix, 0) == 0) return std::string(generated.type);
    }
    const auto found = variables_.find(std::string(value));
    return found == variables_.end() ? std::string{} : found->second->typeName.text;
}

// 预设值：TriggerParams 第三列；反引号表示字符串引号。
std::string TriggerEmitter::PresetValue(std::string_view preset) const {
    const auto* definition = catalog_.Find(Trigger::UiDefinitionKind::Define, preset, "TriggerParams");
    if (definition == nullptr || definition->revisions.empty()) return {};
    for (const auto& [key, value] : definition->Active().fields) {
        if (key != "value") continue;
        const auto parts = SplitDefineValue(value);
        if (parts.size() < 3) return {};
        std::string script = parts[2];
        for (auto& c : script) {
            if (c == '`') c = '"';
        }
        return script;
    }
    return {};
}

std::string TriggerEmitter::BaseType(const std::string& type) const {
    const auto* definition = catalog_.Find(Trigger::UiDefinitionKind::Define, type, "TriggerTypes");
    if (definition == nullptr || definition->revisions.empty()) return type;
    for (const auto& [key, value] : definition->Active().fields) {
        if (key != "value") continue;
        const auto parts = SplitDefineValue(value);
        return parts.size() >= 5 && !parts[4].empty() ? parts[4] : type;
    }
    return type;
}

void TriggerEmitter::PutNativeValue(const Arg& arg, const std::string& slotType) {
    const std::string& value = arg.value.text;
    switch (arg.type) {
    case 0: {
        const std::string preset = PresetValue(value);
        if (preset.empty()) Warn("preset-missing", "预设值“" + value + "”不在函数库定义中，按原文输出。");
        out_.Put(preset.empty() ? value : preset);
        return;
    }
    case 1:
        // “实数变量的值”这类事件要的是变量的名字：原版编辑器认得这一个类型名，把脚本里的变量名写成字符串。
        if (slotType == "VarAsString_Real") out_.Put(QuoteJassString(VariableName(value)));
        else out_.Put(VariableName(value));
        return;
    case 3: {
        if (slotType == "scriptcode") {
            out_.Put(value);
            return;
        }
        const auto kind = types_.LiteralKind(slotType);
        if (kind == Trigger::TriggerTypeSystem::Literal::Real) {
            if (const auto warning = Trigger::CheckTriggerRealLiteral(value)) Warn(warning->code, warning->message);
        }
        const auto validated = types_.ValidateLiteral(slotType, value);
        if (!validated.Succeeded() && (kind == Trigger::TriggerTypeSystem::Literal::ObjectCode
            || kind == Trigger::TriggerTypeSystem::Literal::Integer || kind == Trigger::TriggerTypeSystem::Literal::Other)) {
            for (auto diagnostic : validated.diagnostics) {
                diagnostic.origin = arg.origin;
                // 写出是哪个触发器里的哪个值，作者才能找到要改的地方。
                diagnostic.message += "（" + (trigger_ != nullptr ? "触发器“" + trigger_->name.text + "”，" : std::string{})
                    + slotType + " 固定值：" + std::string(Text::HeadUtf8(value, 80)) + "）";
                diagnostics_.push_back(std::move(diagnostic));
            }
            return;
        }
        const std::string base = BaseType(slotType);
        if (kind == Trigger::TriggerTypeSystem::Literal::String || base == "string" || slotType == "StringExt") {
            out_.Put(QuoteJassString(value));
        } else if (kind == Trigger::TriggerTypeSystem::Literal::ObjectCode) {
            out_.Put("'" + value + "'");
        } else {
            out_.Put(value);
        }
        return;
    }
    default:
        out_.Put(value);
        return;
    }
}

void TriggerEmitter::PutArrayIndex(const Arg& arg, const std::string& name, std::size_t index) {
    if (!arg.indexArgument || *arg.indexArgument >= document_.argumentNodes.size()) return;
    const auto& indexArg = document_.argumentNodes[*arg.indexArgument];
    out_.Put("[");
    if (indexArg.type == 2 && indexArg.callEca && *indexArg.callEca < document_.ecaNodes.size()) {
        // 数组下标里的函数调用按整数槽处理。
        PutCallValue("integer", document_.ecaNodes[*indexArg.callEca], name, index);
    } else {
        PutNativeValue(indexArg, "integer");
        PutArrayIndex(indexArg, name, index);
    }
    out_.Put("]");
}

void TriggerEmitter::PutVar(const Eca& eca, const std::string& name, std::size_t index, bool endLine) {
    const auto* argument = ArgAt(eca, index);
    if (argument == nullptr) {
        Warn("argument-missing", "“" + eca.name.text + "”缺少第 " + std::to_string(index + 1) + " 个参数。");
        return;
    }
    const Slot slot = SlotOf(eca, index);
    if (slot == Slot::Value && !(argument->type == 2 && ResolvedType(eca, index) == "boolexpr")) {
        PutVarOther(eca, index, *argument, name, index);
        return;
    }
    const auto* call = ArgCall(eca, index);
    if (call != nullptr && call->name.text == "Null") {
        out_.Put("null");
        return;
    }
    const std::string function = Numbered(name, index);
    if (endLine || slot == Slot::EventCall || slot == Slot::Value) out_.Put(function);
    else if (slot == Slot::Code) out_.Put("function " + function);
    else if (DeclaredType(eca, index) == "boolcall") out_.Put(function + "()");
    else out_.Put("Condition(function " + function + ")");
}

void TriggerEmitter::PutVarOther(const Eca& owner, std::size_t slot, const Arg& arg, const std::string& name,
    std::size_t index) {
    if (arg.type == 2 && arg.callEca && *arg.callEca < document_.ecaNodes.size()) {
        PutCallValue(ResolvedType(owner, slot), document_.ecaNodes[*arg.callEca], name, index);
        return;
    }
    PutNativeValue(arg, ResolvedType(owner, slot));
    PutArrayIndex(arg, name, index);
}

void TriggerEmitter::PutCallValue(const std::string& slotType, const Eca& call, const std::string& name,
    std::size_t index) {
    const Owned owned(*this, call);
    const std::string child = Numbered(name, index);
    if (call.arguments.size() == 3 && DeclaredType(call, 1) == "ArithmeticOperator") {
        out_.Put("(");
        PutVar(call, child, 0);
        out_.Put(" ");
        PutVar(call, child, 1);
        out_.Put(" ");
        PutVar(call, child, 2);
        out_.Put(")");
        return;
    }
    switch (GuiOf(call)) {
    case Gui::GetEnumUnit:
        out_.Put(enumUnitsInRange_ ? "ydl_unit" : "GetEnumUnit()");
        return;
    case Gui::GetFilterUnit:
        out_.Put(enumUnitsInRange_ ? "ydl_unit" : "GetFilterUnit()");
        return;
    case Gui::YDWECustomScriptCode:
        PutVar(call, child, 0, true);
        return;
    case Gui::YDWEGetAnyTypeLocalVariable:
        LocvarGet(slotType, ArgValue(call, 0), locvar_);
        return;
    case Gui::YDWEGetAnyTypeLocalArray:
        LocvarGetArray(slotType, ArgValue(call, 0), locvar_, [&] { PutVar(call, child, 1); });
        return;
    case Gui::KKAPIGetLocalVariables:
        out_.Put(TrueLocalName(call, false));
        return;
    case Gui::KKAPIGetAnyTypeLocalArray:
        out_.Put(TrueLocalName(call, false) + "[");
        PutVar(call, child, 1);
        out_.Put("]");
        return;
    case Gui::YDWELoadAnyTypeDataByUserData: {
        const auto keyType = LocalTypeOf(call, 0);
        if (keyType.empty()) return;
        out_.Put(Storage(slotType).load + "(" + std::string(kUserDataTable) + ", ");
        PutUserDataTable(keyType, call, name, 1);
        out_.Put(", " + detail::StorageKey(ArgValue(call, 2)) + ")");
        return;
    }
    case Gui::YDWEHaveSavedAnyTypeDataByUserData: {
        const auto keyType = LocalTypeOf(call, 0);
        const auto valueType = LocalTypeOf(call, 2);
        if (keyType.empty() || valueType.empty()) return;
        out_.Put(Storage(valueType).have + "(" + std::string(kUserDataTable) + ", ");
        PutUserDataTable(keyType, call, name, 1);
        out_.Put(", " + detail::StorageKey(ArgValue(call, 3)) + ")");
        return;
    }
    case Gui::YDWEForLoopLocVarIndex:
        out_.Put("ydul_" + ConvertLocalName(ArgValue(call, 0)));
        return;
    case Gui::GetTriggerName:
        out_.Put("\"" + (trigger_ != nullptr ? trigger_->name.text : std::string("未知")) + "\"");
        return;
    case Gui::OperatorString:
        out_.Put("(");
        PutVar(call, child, 0);
        out_.Put(" + ");
        PutVar(call, child, 1);
        out_.Put(")");
        return;
    // KKWE 的以下函数没有同名脚本函数，与 KKWE 的 YDTrigger 一样按 YDHashAny2I(类型, 值) 的展开结果生成
    // （句柄 GetHandleId、字符串 StringHash、实数 R2I、整数与物体类型原值）。
    case Gui::KKGetHandleId: {
        const auto type = LocalTypeOf(call, 0);
        const auto wrap = detail::UserDataTableWrap(type);
        if (type.empty() || !wrap.known)
            Warn("kk-handle-type", "“获取对象handle值”不能把“" + (type.empty() ? ArgValue(call, 0) : type)
                + "”类型转换为整数，生成的调用无法通过语法检查。");
        out_.Put(wrap.prefix);
        PutVar(call, child, 1);
        out_.Put(wrap.suffix);
        return;
    }
    case Gui::KKWEGetObjectTableData:
        // 对象表读取：值类型随所在参数槽（同“读取自定义值”）。
        out_.Put(Storage(slotType).load + "(" + std::string(kUserDataTable) + ", ");
        PutUserDataTable(LocalTypeOf(call, 0), call, child, 1);
        out_.Put(", ");
        PutUserDataTable(LocalTypeOf(call, 2), call, child, 3);
        out_.Put(")");
        return;
    default:
        break;
    }
    const std::string_view callName = call.name.text;
    // 保留实际Property宏调用供注入器识别，再由同源YDTrigger.h展开。
    // 提前展开为EXExecuteScript会丢失cfg登记的依赖；注释不能充当代码依赖。
    if (callName == "YDWEGetObjectPropertyInteger" || callName == "YDWEGetObjectPropertyReal" ||
        callName == "YDWEGetObjectPropertyString") {
        const std::string objectType = Capture([&] { PutVar(call, child, 0); });
        if (ObjectPropertyTable(objectType).empty())
            Warn("object-property-type", "物体属性的类型“" + objectType + "”无法识别。");
    }
    // 事件响应捕获按脚本名匹配；值位置的调用与 YDWE 一致写定义名（如 GetKillingUnitBJ）。
    if (LocvarTriggerData(ScriptName(call))) return;
    out_.Put(call.name.text + "(");
    for (std::size_t i = 0; i < call.arguments.size(); ++i) {
        if (i > 0) out_.Put(", ");
        PutVar(call, child, i);
    }
    out_.Put(")");
}

} // namespace War3Map::Script::detail
