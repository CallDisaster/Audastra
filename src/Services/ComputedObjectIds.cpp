#include "War3MapCore/Services/ComputedObjectIds.h"

#include "War3MapCore/Trigger/TriggerTypes.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
#include <unordered_set>
#include <utility>

namespace War3Map::Services {
namespace {

using Trigger::TriggerTypeSystem;

std::optional<ObjectData::ObjectType> DirectType(std::string_view type) {
    using enum ObjectData::ObjectType;
    if (type == "unitcode") return Unit;
    if (type == "itemcode") return Item;
    if (type == "abilcode" || type == "heroskillcode") return Ability;
    if (type == "buffcode") return Buff;
    if (type == "techcode") return Upgrade;
    if (type == "doodadcode") return Doodad;
    if (type == "destructablecode") return Destructable;
    return {};
}

class Finder {
public:
    Finder(const Trigger::TriggerDocument& document, const Trigger::UiCatalog& catalog, ObjectData::ObjectType type)
        : document_(document), types_(catalog), type_(type) { types_.MemoizeVariableTypes(document); }

    std::vector<ComputedIdPlace> Run() {
        for (const auto& trigger : document_.triggers) {
            trigger_ = trigger.id;
            functions_.clear();
            for (const auto eca : trigger.ecas) Eca(eca);
        }
        return std::move(places_);
    }

private:
    void Eca(std::uint32_t index) {
        if (index >= document_.ecaNodes.size() || !visited_.insert(index).second) return;
        const auto& eca = document_.ecaNodes[index];
        for (std::size_t position = 0; position < eca.arguments.size(); ++position) Argument(eca, position, eca.arguments[position]);
        for (const auto child : eca.children) Eca(child);
    }

    void Argument(const Trigger::EcaNode& owner, std::size_t position, std::uint32_t index) {
        if (index >= document_.argumentNodes.size()) return;
        const auto& argument = document_.argumentNodes[index];
        if (argument.callEca && *argument.callEca < document_.ecaNodes.size()) {
            const auto& call = document_.ecaNodes[*argument.callEca];
            if (ObjectTypeOfTriggerType(types_.ExpectedType(document_, owner, position), &types_) == type_ && Computes(call)
                && functions_.insert(call.name.text).second)
                places_.push_back({trigger_, call.name.text, {}, 0});
            Eca(*argument.callEca);
        }
        // 数组下标里也可能有函数，下标自身是整数，只往里走。
        for (auto next = argument.indexArgument; next && *next < document_.argumentNodes.size();) {
            const auto& nested = document_.argumentNodes[*next];
            if (nested.callEca) Eca(*nested.callEca);
            next = nested.indexArgument;
        }
    }

    // 从已有的单位、物品、事件里读出来的编号不算：没有东西会造出它，就读不到它。
    bool Computes(const Trigger::EcaNode& call) const {
        const auto* definition = types_.Catalog().Find(call.type, call.name.text);
        if (!definition) return true;
        using Literal = TriggerTypeSystem::Literal;
        const auto first = TriggerTypeSystem::DeclaredType(*definition, 0);
        const auto returned = types_.ReturnType(document_, call);
        if (returned == "AnyReturnType" || !ObjectTypeOfTriggerType(returned, &types_)) {
            // 读局部变量、自定义值：写进去的那一处会查到。直接写代码的取值看不出来。
            if (returned != "AnyReturnType") return true;
            for (std::size_t i = 0; i < definition->ArgumentCount(); ++i)
                if (types_.LiteralKind(TriggerTypeSystem::DeclaredType(*definition, i)) == Literal::Script) return true;
            return false;
        }
        if (!call.name.text.starts_with("Get")) return true;
        return !first.empty() && types_.LiteralKind(first) != Literal::Other;
    }

    const Trigger::TriggerDocument& document_;
    TriggerTypeSystem types_;
    ObjectData::ObjectType type_;
    Trigger::StableId trigger_ = 0;
    std::set<std::string> functions_;
    std::unordered_set<std::uint32_t> visited_;
    std::vector<ComputedIdPlace> places_;
};

bool Word(char character) {
    const auto value = static_cast<unsigned char>(character);
    return std::isalnum(value) || value == '_' || value >= 0x80;
}

} // namespace

std::optional<ObjectData::ObjectType> ObjectTypeOfTriggerType(std::string_view uiType, const TriggerTypeSystem* types) {
    std::string type(uiType);
    for (std::size_t depth = 0; types && depth < 64 && !DirectType(type); ++depth) {
        const auto* info = types->Find(type);
        if (!info || info->baseType.empty() || info->baseType == type) break;
        type = info->baseType;
    }
    return DirectType(type);
}

std::vector<ComputedIdPlace> FindComputedObjectIds(const Trigger::TriggerDocument& document,
    const Trigger::UiCatalog& catalog, ObjectData::ObjectType type) {
    return Finder(document, catalog, type).Run();
}

void ScanComputedObjectIds(std::string_view text, const std::string& source, std::vector<ComputedIdPlace>& places) {
    static constexpr std::array<std::string_view, 5> kConversions{"FourCC", "S2Id", "String2Id", "StringToId", "YDWES2Id"};
    const bool lua = source.ends_with(".lua") || source.ends_with(".LUA");
    const std::string_view comment = lua ? "--" : "//";
    std::size_t line = 1, reported = 0;
    const auto report = [&] {
        if (std::exchange(reported, line) != line) places.push_back({0, {}, source, line});
    };
    const auto skipSpace = [&](std::size_t at) {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
        return at;
    };
    char before = 0; // 前一个不是空白的字符，换行时清掉
    for (std::size_t i = 0; i < text.size();) {
        const char character = text[i];
        if (character == '\n') { ++line; ++i; before = 0; continue; }
        if (character == ' ' || character == '\t' || character == '\r') { ++i; continue; }
        if (text.substr(i).starts_with(comment)) {
            while (i < text.size() && text[i] != '\n') ++i;
            continue;
        }
        if (character == '"' || (character == '\'' && lua)) {
            for (++i; i < text.size() && text[i] != character && text[i] != '\n'; ++i) if (text[i] == '\\') ++i;
            if (i < text.size() && text[i] == character) ++i;
            before = character;
            continue;
        }
        if (character == '\'' && i + 5 < text.size() && text[i + 5] == '\'') {
            const auto next = skipSpace(i + 6);
            const bool added = next < text.size() && (text[next] == '+' || text[next] == '-');
            if (added || before == '+') report();
            i += 6;
            before = '\'';
            continue;
        }
        if (Word(character)) {
            std::size_t end = i;
            while (end < text.size() && Word(text[end])) ++end;
            const auto word = text.substr(i, end - i);
            const auto open = skipSpace(end);
            if (open < text.size() && text[open] == '(') {
                // FourCC("hfoo") 写明了编号，按文字就能查到；"A00" .. n 这类拼出来的查不到。
                const auto argument = skipSpace(open + 1);
                bool literal = false;
                if (argument < text.size() && (text[argument] == '"' || (lua && text[argument] == '\''))) {
                    const auto quote = text.find(text[argument], argument + 1);
                    const auto close = quote == std::string_view::npos ? text.size() : skipSpace(quote + 1);
                    literal = close < text.size() && text[close] == ')';
                }
                if (!literal && std::find(kConversions.begin(), kConversions.end(), word) != kConversions.end()) report();
            }
            before = word.back();
            i = end;
            continue;
        }
        before = character;
        ++i;
    }
}

} // namespace War3Map::Services
