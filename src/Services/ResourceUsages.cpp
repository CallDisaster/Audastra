#include "War3MapCore/Services/ResourceUsages.h"

#include "TriggerUsageWalker.h"

#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/Services/NameResolution.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <set>
#include <variant>

namespace War3Map::Services {
namespace {

class Finder {
public:
    Finder(const ResourceUsageInputs& inputs, const ResourcePathMatcher& path, std::span<const ResourceVariation> variations)
        : inputs_(inputs), path_(path), variations_(variations) {
        // 路径偶尔也写在字符串表里：先找出是哪几条，参数和字段只比编号。
        if (inputs.map && inputs.map->Strings())
            for (const auto& entry : inputs.map->Strings()->entries)
                if (Written(entry.value)) strings_.insert(entry.id);
    }

    std::vector<Usage> Run() {
        Triggers();
        Objects();
        if (inputs_.map) MapData(*inputs_.map);
        return std::move(found_);
    }

private:
    // 一个值整个就是路径，或者一段文字里写着它。
    [[nodiscard]] bool Written(std::string_view value) const {
        const auto text = ResourcePathMatcher::Normalize(value);
        return path_.IsValue(text) || path_.Count(text) != 0;
    }
    [[nodiscard]] bool Mentions(std::string_view value) const {
        if (value.empty()) return false;
        if (const auto id = StringReferenceId(value)) return strings_.contains(*id);
        return Written(value);
    }

    void Triggers() {
        if (!inputs_.triggers) return;
        const auto& document = *inputs_.triggers;
        std::optional<Usage> statement; // 正在看的这一条；它的值都看完了才轮到下一条
        bool used = false;
        const auto keep = [&] { if (used) found_.push_back(std::move(*statement)); used = false; };
        TriggerUsageWalker(document,
            [&](Usage usage) { keep(); statement = std::move(usage); return std::size_t{0}; },
            [&](std::size_t, std::string_view value, std::int32_t) { used = used || Mentions(value); },
            [](std::size_t, const std::string&) {}).Walk();
        keep();
        const auto code = [&](std::string owner, std::string name, std::string_view text, bool disabled) {
            const auto line = FirstLine(text);
            if (!line) return;
            Usage usage;
            usage.module = UsageModule::Triggers;
            usage.ownerId = std::move(owner);
            usage.owner = std::move(name);
            usage.place = UsagePlace::CustomCode;
            usage.detail = std::to_string(*line);
            usage.disabled = disabled;
            found_.push_back(std::move(usage));
        };
        code(std::string(kHeaderOwnerId), {}, document.wct.customCode.text, false);
        for (const auto& trigger : document.triggers)
            if (trigger.customTextFlag != 0) code(TriggerOwnerId(trigger.id), trigger.name.text, trigger.customText.text, trigger.enabled == 0);
        for (const auto& variable : document.variables) {
            if (variable.hasDefault == 0 || !Mentions(Text::TrimHorizontal(variable.value.text))) continue;
            Usage usage;
            usage.module = UsageModule::Variables;
            usage.ownerId = "variable:" + variable.name.text;
            usage.owner = variable.name.text;
            usage.place = UsagePlace::VariableInitial;
            usage.detail = variable.value.text;
            found_.push_back(std::move(usage));
        }
    }

    // 代码里第一次写到它的那一行，从 1 数起。
    [[nodiscard]] std::optional<std::size_t> FirstLine(std::string_view text) const {
        if (path_.Count(ResourcePathMatcher::Normalize(text)) == 0) return std::nullopt;
        std::size_t line = 1;
        for (std::size_t begin = 0; begin < text.size(); ++line) {
            auto end = text.find_first_of("\r\n", begin);
            if (end == std::string_view::npos) end = text.size();
            if (path_.Count(ResourcePathMatcher::Normalize(text.substr(begin, end - begin))) != 0) return line;
            begin = end + (text.substr(end).starts_with("\r\n") ? 2 : 1);
        }
        return 1; // 路径断在两行里不会出现；真有就指到开头
    }

    // 装饰物和可破坏物的模型写着不带编号的那个，这个文件是其中一种变化。没写有几种变化时照基础物体，不知道是几种，也算。
    [[nodiscard]] bool Varied(const ObjectData::ObjectRecord& record, const ObjectData::ObjectModification& modification) const {
        if (variations_.empty() || (record.key.type != ObjectData::ObjectType::Doodad && record.key.type != ObjectData::ObjectType::Destructable)
            || !IsField(modification, {"file", "dfil", "bfil"})) return false;
        std::optional<std::uint32_t> count;
        for (const auto& other : record.modifications)
            if (IsField(other, {"numvar", "dvar", "bvar"})) {
                const auto text = ObjectData::ValueToDisplayString(other.value);
                std::uint32_t number = 0;
                if (std::from_chars(text.data(), text.data() + text.size(), number).ec == std::errc{}) count = number;
            }
        const auto model = ResourcePathMatcher::Normalize(ObjectData::ValueToDisplayString(modification.value));
        return std::any_of(variations_.begin(), variations_.end(), [&](const ResourceVariation& variation) {
            return (!count || (*count > 1 && variation.number < *count)) && variation.matcher.IsValue(model);
        });
    }
    static bool IsField(const ObjectData::ObjectModification& modification, std::initializer_list<std::string_view> names) {
        return std::find(names.begin(), names.end(), Text::LowerAscii(modification.key.fieldId)) != names.end();
    }

    void Objects() {
        for (const auto& source : inputs_.objects) {
            const auto look = [&](const ObjectData::ObjectKey& key, const ObjectData::ObjectRecord* record) {
                std::set<std::string_view> fields; // 几个等级写着同一个路径只算一处
                const auto field = [&](const ObjectData::ObjectModification& modification) {
                    const auto text = std::visit([](const auto& value) -> std::string_view {
                        using T = std::decay_t<decltype(value)>;
                        if constexpr (std::is_same_v<T, std::string>) return value;
                        else if constexpr (std::is_same_v<T, ObjectData::AssetPathValue> || std::is_same_v<T, ObjectData::LocalizedStringValue>
                            || std::is_same_v<T, ObjectData::EnumValue>) return value.value;
                        else return {};
                    }, modification.value);
                    if ((!Mentions(text) && !(record && Varied(*record, modification))) || !fields.insert(modification.key.fieldId).second) return;
                    Usage usage;
                    usage.module = UsageModule::Objects;
                    usage.ownerId = ObjectOwnerId(key);
                    usage.owner = key.rawcode;
                    usage.ownerObject = key;
                    usage.place = UsagePlace::ObjectField;
                    usage.detail = modification.key.fieldId;
                    found_.push_back(std::move(usage));
                };
                // 外观另存在一个文件里的，以那边为准：同一个字段两边都有时，普通物编里的旧值已经不用了。
                std::vector<const ObjectData::ObjectModification*> shown;
                if (source.appearance) shown = source.appearance->Fields(key.rawcode, record, source.edited);
                if (record) for (const auto& modification : record->modifications) {
                    if (std::any_of(shown.begin(), shown.end(), [&](const auto* other) { return ObjectData::SameFieldAddress(other->key, modification.key); })) continue;
                    field(modification);
                }
                for (const auto* modification : shown) field(*modification);
            };
            std::set<std::string_view> seen;
            for (const auto& record : source.records) { seen.insert(record.key.rawcode); look(record.key, &record); }
            if (source.appearance)
                for (const auto rawcode : source.appearance->Rawcodes())
                    if (!seen.contains(rawcode)) look({source.type, std::string(rawcode)}, nullptr);
        }
    }

    void MapData(const MapDocument& map) {
        if (map.Sounds()) for (std::size_t index = 0; index < map.Sounds()->entries.size(); ++index) {
            const auto& sound = map.Sounds()->entries[index];
            if (!Mentions(sound.filePath)) continue;
            Usage usage;
            usage.module = UsageModule::Sounds;
            usage.ownerId = "sound:" + std::to_string(index);
            usage.owner = sound.name;
            usage.place = UsagePlace::SoundFile;
            usage.detail = sound.filePath;
            usage.placementIndex = index;
            found_.push_back(std::move(usage));
        }
        if (map.Settings() && (Mentions(map.Settings()->loadingScreen.path) || Mentions(map.Settings()->prologueScreen.path))) {
            Usage usage;
            usage.module = UsageModule::MapSettings;
            usage.ownerId = "settings";
            usage.place = UsagePlace::LoadingScreen;
            found_.push_back(std::move(usage));
        }
    }

    const ResourceUsageInputs& inputs_;
    const ResourcePathMatcher& path_;
    std::span<const ResourceVariation> variations_;
    std::set<std::uint32_t> strings_;
    std::vector<Usage> found_;
};

} // namespace

std::vector<Usage> FindResourceUsages(const ResourceUsageInputs& inputs, const ResourcePathMatcher& path,
    std::span<const ResourceVariation> variations) {
    return Finder(inputs, path, variations).Run();
}

} // namespace War3Map::Services
