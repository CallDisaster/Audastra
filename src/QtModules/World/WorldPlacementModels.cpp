#include "WorldPlacementModels.h"

#include "EditorProject.h"
#include "ProjectObjectCatalog.h"
#include "ObjectNames.h"
#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/Services/PlacementCreation.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/Render/UnitModelFile.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <numbers>
#include <charconv>
#include <cmath>
#include <bit>
#include <cctype>
#include <map>
#include <optional>
#include <set>

namespace War3Map::Modules {
namespace {

using ObjectData::ObjectType;
constexpr int kListedCodes = 12;

std::optional<double> Number(const std::optional<std::string>& text) {
    if (!text) return std::nullopt;
    std::string_view value = *text;
    while (!value.empty() && (value.front() == ' ' || value.front() == '+')) value.remove_prefix(1);
    double result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || !std::isfinite(result)) return std::nullopt;
    return result;
}

// 只有扩展名（".mdl"）的模型字段是常见的“无模型”写法，游戏同样不显示任何模型。
bool Blank(const std::optional<std::string>& text) {
    if (!text || text->empty() || *text == "_" || *text == "-") return true;
    const auto lower = Text::LowerAscii(*text);
    return lower == ".mdl" || lower == ".mdx";
}

// 物编父链（地图覆盖 → 自定义父对象 → 原版目录）上的字段查询；与物编显示共用同一继承解析。
class ObjectFields {
public:
    explicit ObjectFields(const QtProject::EditorProject& project) : project_(project) {}

    // 一次捕获要读整张图几千个摆放，同一种物体的父链和字段只查一遍；捕获期间物编不会变。
    bool Find(ObjectType type, const std::string& rawcode) {
        type_ = type; rawcode_ = rawcode;
        const auto [entry, added] = objects_.try_emplace(std::pair{type, rawcode});
        object_ = &entry->second;
        if (added) { object_->found = Resolve(type, rawcode); object_->chain = chain_; }
        else chain_ = object_->chain;
        return object_->found;
    }
    std::optional<std::string> Text(std::initializer_list<std::string_view> ids) const {
        std::string key;
        for (const auto id : ids) { key += id; key += ','; }
        const auto [entry, added] = object_->texts.try_emplace(std::move(key));
        if (added) entry->second = ObjectFieldValue(chain_, ids);
        return entry->second;
    }
private:
    struct Object {
        bool found = false;
        ObjectInheritanceChain chain;
        std::map<std::string, std::optional<std::string>> texts;
        std::map<std::uint32_t, std::array<float, 3>> tints; // 装饰物每种变化的颜色
    };
    bool Resolve(ObjectType type, const std::string& rawcode) {
        const auto* document = project_.objectDocuments_[static_cast<std::size_t>(type)].get();
        const auto* catalog = project_.standardCatalog_.get();
        const ObjectData::ObjectKey key{type, rawcode};
        if (document && document->FindObject(key)) {
            chain_ = ResolveObjectInheritance(*document, key, catalog);
            return true;
        }
        const auto* native = document ? nullptr : project_.nativeObjectDocuments_[static_cast<std::size_t>(type)].get();
        if (native && native->FindObject(key)) {
            chain_ = ResolveNativeObjectInheritance(*native, key, catalog);
            return true;
        }
        chain_ = {};
        chain_.standardBase = catalog ? catalog->Find(type, rawcode) : nullptr;
        return chain_.standardBase != nullptr;
    }
public:
    Services::PlacementTextFact FieldFact(std::string_view canonical, std::initializer_list<std::string_view> aliases,
        std::vector<Services::PlacementFieldOrigin>& origins) const {
        Services::PlacementTextFact fact;
        for (const auto* record : chain_.records) for (const auto& modification : record->modifications) {
            auto field = modification.key.fieldId;
            std::transform(field.begin(), field.end(), field.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (std::find(aliases.begin(), aliases.end(), field) == aliases.end()) continue;
            const bool lni = project_.objectDocuments_[static_cast<std::size_t>(type_)] != nullptr;
            Services::PlacementFieldOrigin origin{std::string(canonical), record->key.rawcode,
                lni ? "map-effective-lni" : "map-effective-native",
                std::string(lni ? ObjectData::LniFileName(type_) : ObjectData::NativeFileName(type_)), {}};
            if (modification.origin) {
                if (!modification.origin->source.empty()) {
                    const auto path = modification.origin->source.generic_u8string();
                    origin.sourcePath.assign(reinterpret_cast<const char*>(path.data()), path.size());
                }
                origin.byteOffset = modification.origin->offset;
                if (!modification.origin->fingerprint.empty()) origin.sourceId += ":" + modification.origin->fingerprint;
            }
            if (!modification.sourceKey.empty()) origin.sourceId += ":" + modification.sourceKey;
            origins.push_back(std::move(origin));
            if (modification.valueWasOpaque) {
                fact.state = Services::PlacementFieldState::Opaque; fact.reason = "有效覆盖字段不透明，未猜默认值。";
            } else { fact.state = Services::PlacementFieldState::Known; fact.value = ObjectData::ValueToDisplayString(modification.value); }
            return fact;
        }
        if (!chain_.IsComplete()) { fact.reason = chain_.reason.toStdString(); return fact; }
        if (chain_.standardBase) for (const auto alias : aliases) {
            const auto found = chain_.standardBase->fields.find(std::string(alias));
            if (found == chain_.standardBase->fields.end()) continue;
            const auto origin = BaseOrigin<Services::PlacementFieldOrigin>(canonical, {alias});
            if (!origin) { fact.reason = "基础有效字段缺少实际来源身份。"; return fact; }
            origins.push_back(*origin);
            fact.state = Services::PlacementFieldState::Known; fact.value = found->second; return fact;
        }
        fact.state = Services::PlacementFieldState::Absent; fact.reason = "完整物编父链没有此字段。"; return fact;
    }
    Services::PlacementTextFact ModelFact(std::vector<Services::PlacementFieldOrigin>& origins) const {
        switch (type_) {
        case ObjectType::Doodad: return FieldFact("dfil", {"file", "dfil"}, origins);
        case ObjectType::Destructable: return FieldFact("bfil", {"file", "bfil"}, origins);
        case ObjectType::Unit: return FieldFact("umdl", {"file", "umdl"}, origins);
        case ObjectType::Item: return FieldFact("ifil", {"file", "ifil"}, origins);
        default: return {};
        }
    }
    std::shared_ptr<const Services::PlacementPresentationFields> Presentation() const {
        const auto key = std::pair{type_, rawcode_};
        if (const auto found = presentations_.find(key); found != presentations_.end()) return found->second;
        auto result = std::make_shared<Services::PlacementPresentationFields>();
        const auto read = [&](std::string_view canonical, std::initializer_list<std::string_view> aliases) {
            Services::PlacementTextFact fact;
            for (const auto* record : chain_.records) for (const auto& modification : record->modifications) {
                auto field = modification.key.fieldId;
                std::transform(field.begin(), field.end(), field.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (std::find(aliases.begin(), aliases.end(), field) == aliases.end()) continue;
                const bool lni = project_.objectDocuments_[static_cast<std::size_t>(type_)] != nullptr;
                Services::PlacementFieldOrigin origin{std::string(canonical), record->key.rawcode,
                    lni ? "map-effective-lni" : "map-effective-native",
                    std::string(lni ? ObjectData::LniFileName(type_) : ObjectData::NativeFileName(type_)), {}};
                if (modification.origin) {
                    if (!modification.origin->source.empty()) {
                        const auto source = modification.origin->source.generic_u8string();
                        origin.sourcePath.assign(reinterpret_cast<const char*>(source.data()), source.size());
                    }
                    origin.byteOffset = modification.origin->offset;
                    if (!modification.origin->fingerprint.empty()) origin.sourceId += ":" + modification.origin->fingerprint;
                }
                if (!modification.sourceKey.empty()) origin.sourceId += ":" + modification.sourceKey;
                result->origins.push_back(std::move(origin));
                if (modification.valueWasOpaque) {
                    fact.state = Services::PlacementFieldState::Opaque; fact.reason = "有效物编覆盖值不透明，未转成默认值。";
                } else {
                    fact.state = Services::PlacementFieldState::Known;
                    fact.value = ObjectData::ValueToDisplayString(modification.value);
                }
                return fact;
            }
            if (!chain_.IsComplete()) { fact.reason = chain_.reason.toStdString(); return fact; }
            if (chain_.standardBase) for (const auto alias : aliases) {
                const auto found = chain_.standardBase->fields.find(std::string(alias));
                if (found == chain_.standardBase->fields.end()) continue;
                const auto origin = BaseOrigin<Services::PlacementFieldOrigin>(canonical, {alias});
                if (!origin) { fact.reason = "基础有效字段缺少实际来源身份。"; return fact; }
                result->origins.push_back(*origin);
                fact.state = Services::PlacementFieldState::Known; fact.value = found->second; return fact;
            }
            fact.state = Services::PlacementFieldState::Absent; return fact;
        };
        result->category = read("bcat", {"bcat", "category"});
        result->modelPath = read("bfil", {"bfil", "file"});
        result->pathingTexture = read("bptx", {"bptx", "pathtex"});
        const auto helper = read("buch", {"buch", "useclickhelper"});
        result->useClickHelper.state = helper.state; result->useClickHelper.reason = helper.reason;
        if (helper.state == Services::PlacementFieldState::Known) {
            if (helper.value == "1") result->useClickHelper.value = true;
            else if (helper.value == "0") result->useClickHelper.value = false;
            else {
                result->useClickHelper.state = Services::PlacementFieldState::Unavailable;
                result->useClickHelper.reason = "有效buch不是明确的0/1整数；未按非零猜辅助分类。";
            }
        }
        presentations_.emplace(key, result); return result;
    }
    bool IsPathingHelper() const {
        const auto key = std::pair{type_, rawcode_};
        if (const auto found = helpers_.find(key); found != helpers_.end()) return found->second;
        // 只复用公共分类。此阶段没有资源reader，绝不将其footprint当作占地证据。
        Services::PlacementPresentationContext context{{}, "world-effective-field-classification-v1", {}};
        Services::PlacementPresentationInput input{{type_, rawcode_}, {}, {}, *Presentation()};
        const auto row = Services::QueryPlacementPresentation(context, {}, context.resourceIdentity, input);
        const bool helper = row.Succeeded() && row.value->kind == Services::PlacementPresentationKind::PathingBlockerHelper;
        helpers_.emplace(key, helper); return helper;
    }
    // 装饰物的默认缩放、可破坏物的固定朝向与两类物体的倾斜上限；按类型算一次，不逐个摆放查父链。
    struct PlacedShape { float scale = 1; std::optional<float> facing; std::optional<Render::ModelGroundTilt> tilt; };
    const PlacedShape& Shape() const {
        const auto [entry, added] = shapes_.try_emplace(std::pair{type_, rawcode_});
        auto& shape = entry->second;
        if (!added) return shape;
        const bool doodad = type_ == ObjectType::Doodad;
        // 游戏把物编的默认缩放乘在摆放缩放上（可破坏物没有这个字段）；小于 0.01 时按 1。
        if (doodad)
            if (const auto scale = static_cast<float>(Value({"defscale", "ddes"}, 1)); std::isfinite(scale) && scale >= 0.01f)
                shape.scale = scale;
        // 可破坏物写了固定朝向时，游戏不看地图里存的朝向（1.27a 用桥的样本核对）。
        if (!doodad)
            if (const auto facing = Value({"fixedrot", "bfxr"}, -1); std::isfinite(facing) && facing >= 0)
                shape.facing = static_cast<float>(std::fmod(facing, 360.0) * std::numbers::pi / 180);
        Render::ModelGroundTilt limits;
        limits.maxPitch = static_cast<float>(doodad ? Value({"maxpitch", "dmap"}, 0) : Value({"maxpitch", "bmap"}, 0));
        limits.maxRoll = static_cast<float>(doodad ? Value({"maxroll", "dmar"}, 0) : Value({"maxroll", "bmar"}, 0));
        limits.radius = static_cast<float>(doodad ? Value({"visradius", "dvis"}, 0) : Value({"radius", "brad"}, 0));
        if ((limits.maxPitch != 0 || limits.maxRoll != 0) && std::isfinite(limits.maxPitch) && std::isfinite(limits.maxRoll)
            && std::isfinite(limits.radius)) shape.tilt = limits;
        return shape;
    }
    // 可破坏物与地面有关的物编；都没有时为空。
    std::shared_ptr<const Render::ModelGroundObject> GroundObject() const {
        const auto [entry, added] = groundObjects_.try_emplace(rawcode_);
        if (!added) return entry->second;
        Render::ModelGroundObject object;
        object.walkable = Value({"walkable", "bwal"}, 0) != 0;
        if (const auto texture = Text({"pathtex", "bptx"}); !Blank(texture)) {
            object.pathTexture = *texture;
            if (const auto height = static_cast<float>(Value({"flyh", "bflh"}, 0)); std::isfinite(height) && height > 0) object.flyOver = height;
        }
        if (object.walkable || !object.pathTexture.empty()) entry->second = std::make_shared<const Render::ModelGroundObject>(std::move(object));
        return entry->second;
    }
    double Value(std::initializer_list<std::string_view> ids, double fallback) const { return Number(Text(ids)).value_or(fallback); }
    // 原版目录里有标了冰封王座版本的单位用这个模型：游戏自带它的 _V1 文件。模型路径为 MdxModelFile 的结果。
    bool StockExpansionModel(std::string_view modelFile) const {
        if (!stockExpansionModels_) {
            stockExpansionModels_.emplace();
            if (const auto* catalog = project_.standardCatalog_.get()) for (const auto& entry : catalog->Entries()) {
                if (entry.key.type != ObjectType::Unit) continue;
                const auto flags = Number(std::string(entry.Field("fileverflags")));
                if (flags && (static_cast<std::int32_t>(*flags) & Render::kUnitModelVersionExpansion))
                    stockExpansionModels_->insert(War3Map::Text::LowerAscii(Render::MdxModelFile(entry.Field("file"), 0, 1)));
            }
        }
        return stockExpansionModels_->contains(War3Map::Text::LowerAscii(modelFile));
    }
    std::string AnimationProperties() const {
        const auto properties = Text({"uani", "animprops"});
        return Blank(properties) ? std::string{} : *properties;
    }
    // 0..255 的颜色分量（缺省 255）。
    std::array<float, 3> Tint(std::initializer_list<std::string_view> red, std::initializer_list<std::string_view> green,
        std::initializer_list<std::string_view> blue) const {
        const auto channel = [&](std::initializer_list<std::string_view> ids) {
            return static_cast<float>(std::clamp(Value(ids, 255), 0.0, 255.0) / 255.0);
        };
        return {channel(red), channel(green), channel(blue)};
    }
    // 装饰物每种变化各有一组颜色：原版表是 vertR01..vertR10 这样的列，地图里的 dvr1 等字段带着从 1 起的变化编号。
    // 没带编号的不生效，和游戏一致。
    std::array<float, 3> DoodadTint(std::uint32_t variation) const {
        const auto [entry, added] = object_->tints.try_emplace(variation);
        if (!added) return entry->second;
        const auto channel = [&](std::string_view field, std::string_view column) {
            std::optional<std::string> text;
            for (const auto* record : chain_.records) {
                for (const auto& modification : record->modifications)
                    if (modification.key.variation == variation + 1 && War3Map::Text::LowerAscii(modification.key.fieldId) == field)
                        text = ObjectData::ValueToDisplayString(modification.value);
                if (text) break;
            }
            if (!text && chain_.IsComplete() && chain_.standardBase) {
                const auto number = std::to_string(variation + 1);
                text = std::string(chain_.standardBase->Field(std::string(column) + (number.size() < 2 ? "0" : "") + number));
            }
            return static_cast<float>(std::clamp(Number(text).value_or(255), 0.0, 255.0) / 255.0);
        };
        return entry->second = {channel("dvr1", "vertr"), channel("dvg1", "vertg"), channel("dvb1", "vertb")};
    }
    Services::BuildingSplatEffectiveFields BuildingSplat() const {
        Services::BuildingSplatEffectiveFields result;
        if (!chain_.IsComplete()) { result.reason = chain_.reason.toStdString(); return result; }
        const auto read = [&](std::string_view canonical, std::initializer_list<std::string_view> aliases) {
            const auto value = Text(aliases);
            if (!value) return value;
            for (const auto* record : chain_.records) for (const auto& modification : record->modifications) {
                auto field = modification.key.fieldId;
                std::transform(field.begin(), field.end(), field.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (std::find(aliases.begin(), aliases.end(), field) == aliases.end()) continue;
                const auto index = static_cast<std::size_t>(type_);
                const bool lni = project_.objectDocuments_[index] != nullptr;
                Services::BuildingSplatFieldOrigin origin;
                origin.field = canonical; origin.objectRawcode = record->key.rawcode;
                origin.sourceId = lni ? "map-effective-lni" : "map-effective-native";
                origin.sourcePath = std::string(lni ? ObjectData::LniFileName(type_) : ObjectData::NativeFileName(type_));
                if (modification.origin) {
                    if (!modification.origin->source.empty()) origin.sourcePath = IO::GenericPathUtf8(modification.origin->source);
                    origin.byteOffset = modification.origin->offset;
                    if (!modification.origin->fingerprint.empty()) origin.sourceId += ":" + modification.origin->fingerprint;
                }
                if (!modification.sourceKey.empty()) origin.sourceId += ":" + modification.sourceKey;
                result.origins.push_back(std::move(origin));
                return modification.valueWasOpaque ? std::optional<std::string>{} : value;
            }
            const auto origin = BaseOrigin<Services::BuildingSplatFieldOrigin>(canonical, aliases);
            if (origin) result.origins.push_back(*origin);
            else return std::optional<std::string>{};
            return value;
        };
        const auto uubs = read("uubs", {"uubs", "ubersplat"});
        if (!uubs) {
            std::vector<Services::PlacementFieldOrigin> absentOrigins, buildingOrigins, heroOrigins, creepOrigins;
            const auto fact = FieldFact("uubs", {"uubs", "ubersplat"}, absentOrigins);
            const auto building = FieldFact("ubdg", {"ubdg", "isbldg"}, buildingOrigins);
            const auto hero = FieldFact("hero", {"hero"}, heroOrigins);
            const auto creep = FieldFact("creep", {"creep"}, creepOrigins);
            const auto flag = [](const Services::PlacementTextFact& fact) -> std::optional<bool> {
                if (fact.state != Services::PlacementFieldState::Known) return {};
                if (fact.value == "1") return true;
                if (fact.value == "0") return false;
                return {};
            };
            ObjectData::ObjectFieldContext context;
            context.rawcode = rawcode_; context.hero = flag(hero); context.creep = flag(creep);
            context.building = flag(building); context.item = type_ == ObjectType::Item;
            if (chain_.standardBase) {
                context.baseCode = std::string(chain_.standardBase->Field("code"));
                if (context.baseCode.empty()) context.baseCode = chain_.standardBase->key.rawcode;
            }
            const auto* definition = project_.objectFieldSchema_
                ? project_.objectFieldSchema_->FindNative(ObjectType::Unit, "uubs") : nullptr;
            const auto explicitFlag = [&](std::string_view key, std::string_view value) {
                if (!definition) return false;
                const auto found = definition->metadata.find(std::string(key));
                return found != definition->metadata.end() && found->second == value;
            };
            if (fact.state == Services::PlacementFieldState::Absent && absentOrigins.empty()
                && building.state == Services::PlacementFieldState::Known && building.value == "0" && !buildingOrigins.empty()
                && definition && definition->useBuilding && !definition->useUnit
                && explicitFlag("usebuilding", "1") && explicitFlag("useunit", "0")
                && context.hero.has_value() && context.creep.has_value() && !heroOrigins.empty() && !creepOrigins.empty()
                && !definition->sourceField.empty() && !definition->sourceTable.empty()
                && !project_.objectFieldSchema_->AppliesTo(*definition, context)) {
                result.complete = true;
                result.configuration = Services::BuildingSplatConfiguration::NotApplicableToNonBuilding;
                result.reason = "完整父链的uubs为Absent；有效ubdg=0，实际hero/creep类别已确认，共用字段schema对该对象明确不适用。";
                for (const auto& origin : buildingOrigins) result.origins.push_back({origin.field, origin.objectRawcode,
                    origin.sourceId, origin.sourcePath, origin.byteOffset});
                for (const auto* origins : {&heroOrigins, &creepOrigins})
                    for (const auto& origin : *origins) result.origins.push_back({origin.field, origin.objectRawcode,
                        origin.sourceId, origin.sourcePath, origin.byteOffset});
                // Schema保留declared table和原metadata标记；没有原文件行offset，不伪造定位。
                result.origins.push_back({"uubs-applicability-schema", rawcode_,
                    "object-field-schema:uubs:usebuilding=1:useunit=0:usehero=" + std::to_string(definition->useHero)
                        + ":usecreep=" + (definition->metadata.contains("usecreep") ? std::to_string(definition->useCreep) : "default-true")
                        + ":context.hero=" + std::to_string(*context.hero) + ":context.creep=" + std::to_string(*context.creep)
                        + ":context.item=0",
                    "declared-table:" + definition->sourceTable + ":field:" + definition->sourceField, {}});
                return result;
            }
            if (fact.state == Services::PlacementFieldState::Absent && (!context.hero.has_value() || !context.creep.has_value())) {
                result.reason = "原uubs为Absent，但实际hero/creep类别未确认；未把缺分类当false或推断字段不适用。";
                return result;
            }
            result.reason = "有效uubs缺失或不透明；未猜空贴画。"; return result;
        }
        result.uubs = *uubs;
        if (uubs->empty() || *uubs == "_") { result.complete = true; return result; }
        const std::array<std::optional<std::string>, 3> colors{
            read("uclr", {"uclr", "red"}), read("uclg", {"uclg", "green"}), read("uclb", {"uclb", "blue"})};
        for (std::size_t i = 0; i < colors.size(); ++i) {
            if (!colors[i]) { result.reason = "建筑贴画tint字段缺失或不透明；未填默认255。"; return result; }
            const auto& text = *colors[i]; std::uint32_t channel = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), channel);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || channel > 255) {
                result.reason = "建筑贴画tint不是0..255的整数；未clamp或猜默认值。"; return result;
            }
            result.tint[i] = static_cast<std::uint8_t>(channel);
        }
        result.complete = true; return result;
    }

private:
    template <typename Origin>
    std::optional<Origin> BaseOrigin(std::string_view canonical, std::initializer_list<std::string_view> aliases) const {
        const auto* base = chain_.standardBase;
        if (!base) return {};
        const auto effective = QtProject::ProjectEffectiveObjectCatalog(project_);
        if (effective) {
            for (const auto alias : aliases) {
                if (!base->fields.contains(std::string(alias))) continue;
                const auto source = base->fieldSourceFiles.find(std::string(alias));
                const auto* input = source == base->fieldSourceFiles.end() ? nullptr : effective->Input(source->second);
                if (!input || !input->present) return {};
                return Origin{std::string(canonical), base->key.rawcode,
                    input->location.sourceId + '|' + input->containerIdentity + '|' + input->sha256,
                    input->location.sourcePath, {}};
            }
            return {};
        }
        // 离线字段服务仍可接收外部构造目录，但不把逻辑文件集合伪装成实际容器。
        if (base->sourceFiles.empty()) return {};
        std::string paths;
        for (const auto& source : base->sourceFiles) paths += std::to_string(source.size()) + ':' + source;
        return Origin{std::string(canonical), base->key.rawcode, "standard-effective-source-set", std::move(paths), {}};
    }
    const QtProject::EditorProject& project_;
    ObjectInheritanceChain chain_;
    ObjectType type_ = ObjectType::Unit;
    std::string rawcode_;
    std::map<std::pair<ObjectType, std::string>, Object> objects_;
    Object* object_ = nullptr; // Find 找到的这一种；Find 之前不能查字段
    mutable std::map<std::pair<ObjectType, std::string>, std::shared_ptr<const Services::PlacementPresentationFields>> presentations_;
    mutable std::map<std::pair<ObjectType, std::string>, PlacedShape> shapes_;
    mutable std::map<std::string, std::shared_ptr<const Render::ModelGroundObject>> groundObjects_; // 可破坏物 rawcode
    mutable std::optional<std::set<std::string>> stockExpansionModels_; // 小写模型文件名，用到时才从原版目录收集
    mutable std::map<std::pair<ObjectType, std::string>, bool> helpers_; // 当前只读capture一次分类，不逐实例重算SHA。
};

void Unresolved(WorldPlacementCapture& capture, WorldUnresolvedPlacement row) {
    ++capture.unresolved;
    const auto& rawcode = row.owner.rawcode;
    const auto code = QString::fromLatin1(rawcode.data(), static_cast<qsizetype>(rawcode.size()));
    if (capture.unresolvedCodes.size() < kListedCodes && !capture.unresolvedCodes.contains(code)) capture.unresolvedCodes << code;
    capture.unresolvedRows.push_back(std::move(row));
}

Render::ModelInstanceRequest Place(const MapData::PlacementTransform& placement, std::string model) {
    Render::ModelInstanceRequest request;
    request.modelPath = std::move(model);
    request.position = placement.position;
    request.angle = placement.rotation;
    request.scale = placement.scale;
    return request;
}

void UnitPresentation(const ObjectFields& fields, Render::ModelInstanceRequest& request) {
    Render::ModelSelectionDescription display;
    display.rawPlacementZ = request.position[2];
    if (const auto scale = Number(fields.Text({"ussc", "scale"})); scale && *scale >= 0 && *scale <= 1000000) {
        display.circleScale = static_cast<float>(*scale); display.circleScaleKnown = true;
    }
    display.circleHeight = static_cast<float>(fields.Value({"uslz", "selz"}, 0));
    display.circleOnWater = fields.Value({"usew", "selcirconwater"}, 0) != 0;
    display.scalesProjectiles = fields.Value({"uscb", "scalebull"}, 0) != 0;
    const auto movement = fields.Text({"umvt", "movetp"});
    if (movement && *movement == "fly") {
        const auto height = fields.Value({"umvh", "moveheight"}, 0);
        if (std::isfinite(static_cast<float>(height)) && std::isfinite(static_cast<float>(request.position[2] + height))) {
            display.flyHeightOffset = static_cast<float>(height);
            display.heightPreviewApproximate = true;
        }
    }
    request.selection = display;
    MapData::UnitGroundRule rule;
    rule.points = static_cast<std::uint8_t>(std::clamp(fields.Value({"elevpts", "uept"}, 1), 0.0, 255.0));
    if (const auto radius = static_cast<float>(fields.Value({"elevrad", "uerd"}, 50)); std::isfinite(radius)) rule.radius = radius;
    rule.structure = fields.Value({"isbldg", "ubdg"}, 0) != 0;
    rule.flying = movement && *movement == "fly";
    request.unitGround = rule;
    // 单位随坡面倾斜的上限在物编里是角度；取样半径就是上面的 elevRad。
    constexpr float degree = std::numbers::pi_v<float> / 180;
    Render::ModelGroundTilt limits{static_cast<float>(fields.Value({"maxpitch", "umxp"}, 0)) * degree,
        static_cast<float>(fields.Value({"maxroll", "umxr"}, 0)) * degree, rule.radius, rule.radius * 2.5f};
    if ((std::abs(limits.maxPitch) >= 0.001f || std::abs(limits.maxRoll) >= 0.001f) && std::isfinite(limits.maxPitch)
        && std::isfinite(limits.maxRoll)) request.groundTilt = limits;
    // 游戏按移动类型落地：船（float）和悬浮（hover）在有水处取地面与水面的高者，
    // 两栖（amph）只在深水里浮上水面，其余站在地面上。
    request.groundAnchor = movement && (*movement == "float" || *movement == "hover") ? Render::ModelGroundAnchor::GroundOrWater
        : movement && *movement == "amph" ? Render::ModelGroundAnchor::GroundOrDeepWater : Render::ModelGroundAnchor::Ground;
}

std::uint32_t Variation(std::int32_t variation, double count) {
    const auto total = static_cast<std::uint32_t>(std::clamp(count, 1.0, 1024.0));
    return static_cast<std::uint32_t>(std::clamp(variation, 0, static_cast<std::int32_t>(total) - 1));
}

} // namespace

std::optional<std::string> WorldUnitMovementType(const QtProject::EditorProject& project, const std::string& rawcode) {
    ObjectFields fields(project);
    if (!fields.Find(ObjectType::Unit, rawcode)) return std::nullopt;
    return fields.Text({"umvt", "movetp"}).value_or(std::string{});
}

std::optional<float> WorldPlacementWaterSurface(const WorldPlacementGround& ground, double x, double y, bool deepOnly) {
    if (!ground.terrain || !ground.waterSurfaceOffset || !std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    const auto& terrain = *ground.terrain;
    const auto width = terrain.header.width, height = terrain.header.height;
    if (width == 0 || height == 0 || terrain.vertices.size() != static_cast<std::size_t>(width) * height) return std::nullopt;
    // 最近顶点，原点与 SampleGroundHeight 的显示副本相同。
    const auto& origin = terrain.vertices.front().position;
    const double column = std::floor((x - origin[0]) / MapData::TerrainGridSnapshot::tileSize + 0.5);
    const double row = std::floor((y - origin[1]) / MapData::TerrainGridSnapshot::tileSize + 0.5);
    if (!(column >= 0 && row >= 0 && column < width && row < height)) return std::nullopt;
    const auto& vertex = terrain.vertices[static_cast<std::size_t>(row) * width + static_cast<std::size_t>(column)];
    if (!vertex.HasWater()) return std::nullopt;
    const float surface = vertex.waterBaseHeight + *ground.waterSurfaceOffset, bottom = vertex.position[2];
    if (!std::isfinite(surface) || !(surface > bottom)) return std::nullopt;
    if (deepOnly && (!ground.deepWaterLevel || !(bottom <= surface - *ground.deepWaterLevel))) return std::nullopt;
    return surface;
}

namespace {
// 可破坏物的路径贴图大小；没有或还没读到时为 0。
MapData::PathTextureSize PathTextureOf(const Render::ModelInstanceRequest& request, const WorldPlacementGround& ground) {
    if (!request.groundObject || request.groundObject->pathTexture.empty() || !ground.pathTextures) return {};
    const auto found = ground.pathTextures->find(request.groundObject->pathTexture);
    return found == ground.pathTextures->end() ? MapData::PathTextureSize{} : found->second;
}
} // namespace

std::array<float, 3> WorldPlacementDisplayPosition(const Render::ModelInstanceRequest& request,
    const std::array<float, 3>& rawPosition, const WorldPlacementGround& ground) {
    using Render::ModelGroundAnchor;
    auto result = rawPosition;
    if (request.groundObject) {
        const auto point = MapData::GameDestructablePoint({rawPosition[0], rawPosition[1]}, request.angle, PathTextureOf(request, ground));
        return {point[0], point[1], rawPosition[2]};
    }
    if (request.groundAnchor != ModelGroundAnchor::Stored && ground.terrain)
        if (auto height = MapData::UnitGroundHeight(request.unitGround.value_or(MapData::UnitGroundRule{}), *ground.terrain,
                ground.flyers.get(), rawPosition[0], rawPosition[1], request.angle, ground.surfaces.get()); height && std::isfinite(*height)) {
            if (request.groundAnchor == ModelGroundAnchor::GroundOrWater || request.groundAnchor == ModelGroundAnchor::GroundOrDeepWater)
                if (const auto water = WorldPlacementWaterSurface(ground, rawPosition[0], rawPosition[1],
                        request.groundAnchor == ModelGroundAnchor::GroundOrDeepWater); water && *water > *height)
                    height = water;
            result[2] = *height; // 地图外或没有地面的点保持原 Z。
        }
    if (request.selection && request.selection->heightPreviewApproximate)
        result[2] += request.selection->flyHeightOffset;
    return result;
}

std::array<float, 3> WorldPlacementTilt(const Render::ModelInstanceRequest& request, const WorldPlacementGround& ground) {
    if (!request.groundTilt) return {};
    return Render::ModelGroundTiltAngles(*request.groundTilt, request.position, request.angle,
        [&](double x, double y) -> std::optional<float> {
            if (!ground.terrain) return std::nullopt;
            if (!request.unitGround) return MapData::SampleGroundHeight(*ground.terrain, x, y);
            const auto height = request.unitGround->flying && ground.flyers ? std::optional(ground.flyers->Sample(x, y))
                : MapData::SampleTileGroundHeight(*ground.terrain, x, y);
            if (const auto surface = height && ground.surfaces ? ground.surfaces->Sample(x, y) : std::nullopt; surface && *surface > *height)
                return surface;
            return height;
        });
}

std::array<float, 2> NearestPlacementPoint(const Render::ModelInstanceRequest& request, std::array<float, 2> point,
    const WorldPlacementGround& ground) {
    return MapData::NearestDestructablePoint(point, request.angle, PathTextureOf(request, ground));
}

std::size_t SnapDestructables(std::span<Render::ModelInstanceRequest> requests, const WorldPlacementGround& ground) {
    std::size_t changed = 0;
    for (auto& request : requests) {
        if (!request.groundObject) continue;
        const auto position = WorldPlacementDisplayPosition(request, request.position, ground);
        if (position == request.position) continue;
        request.position = position; request.tilt = WorldPlacementTilt(request, ground); ++changed;
    }
    return changed;
}

std::size_t RegroundPlacements(std::span<Render::ModelInstanceRequest> requests, const WorldPlacementGround& ground) {
    std::size_t changed = 0;
    if (!ground.terrain) return changed;
    for (auto& request : requests) {
        if (request.groundAnchor == Render::ModelGroundAnchor::Stored) continue;
        auto raw = request.position;
        if (request.selection && request.selection->heightPreviewApproximate) raw[2] -= request.selection->flyHeightOffset;
        const auto position = WorldPlacementDisplayPosition(request, raw, ground);
        const auto tilt = WorldPlacementTilt(request, ground);
        if (position == request.position && tilt == request.tilt) continue;
        request.position = position; request.tilt = tilt; ++changed;
    }
    return changed;
}

namespace {
// 先找的模型文件与它不存在时改用的模型文件。
struct ModelVariantPaths { std::string variant, base; };
// 物编写的模型。
std::optional<std::string> ModelField(const ObjectFields& fields, ObjectType type) {
    return fields.Text(type == ObjectType::Doodad ? std::initializer_list<std::string_view>{"file", "dfil"}
        : type == ObjectType::Destructable ? std::initializer_list<std::string_view>{"file", "bfil"}
        : type == ObjectType::Unit ? std::initializer_list<std::string_view>{"file", "umdl"}
                                   : std::initializer_list<std::string_view>{"file", "ifil"});
}
// 装饰物和可破坏物有几种变化；别的类型只有一种。
double VariationField(const ObjectFields& fields, ObjectType type) {
    return type == ObjectType::Doodad ? fields.Value({"numvar", "dvar"}, 1)
        : type == ObjectType::Destructable ? fields.Value({"numvar", "bvar"}, 1) : 1;
}
std::optional<Render::ModelInstanceRequest> RequestFromFields(const ObjectFields& fields, ObjectType type,
    const MapData::PlacementTransform& placement, std::int32_t owner, std::int32_t teamColor, std::int32_t variationIndex,
    const WorldPlacementGround& ground, ModelVariantPaths* variant = nullptr) {
    const bool doodad = type == ObjectType::Doodad;
    const bool destructable = type == ObjectType::Destructable;
    const bool unit = type == ObjectType::Unit;
    const bool helper = destructable && fields.IsPathingHelper();
    const auto model = ModelField(fields, type);
    if (Blank(model) && !helper) return std::nullopt;
    const auto count = VariationField(fields, type);
    const auto variation = doodad || destructable ? Variation(variationIndex, count) : 0;
    auto request = Place(placement, Blank(model) ? std::string{} : Render::MdxModelFile(*model, variation,
        static_cast<std::uint32_t>(std::max(1.0, count))));
    if (variant && !Blank(model) && count > 1) *variant = {request.modelPath, Render::MdxModelFile(*model, 0, 1)};
    if (unit) {
        const auto version = static_cast<std::int32_t>(std::clamp(fields.Value({"fileverflags", "uver"}, 0), 0.0, 3.0));
        if (auto expansion = Render::ExpansionUnitModelFile(request.modelPath, version)) {
            // 有没有 _V1 文件由后台按实际来源判定；判定前，原版自带的先用 _V1，其余（多半换了自定义模型）先用原来的模型。
            if (variant) *variant = {*expansion, request.modelPath};
            if (fields.StockExpansionModel(request.modelPath)) request.modelPath = std::move(*expansion);
        }
        request.animationProperties = fields.AnimationProperties();
        UnitPresentation(fields, request);
    }
    if (destructable) {
        if (auto texture = fields.Text({"texfile", "btxf"}); !Blank(texture)) {
            if (texture->find('.') == std::string::npos) *texture += ".blp";
            request.replaceableTexture = std::move(*texture);
        }
        request.tint = fields.Tint({"colorr", "bvcr"}, {"colorg", "bvcg"}, {"colorb", "bvcb"});
        request.groundObject = fields.GroundObject();
        if (const auto& facing = fields.Shape().facing) { request.angle = *facing; request.fixedFacing = true; }
        request.position = WorldPlacementDisplayPosition(request, request.position, ground); // 占地怎么摆取决于朝向，放在它之后
        // 编辑辅助采用真实来源平面尺寸，原版缩放/锚点未取证；不改持久PlacementTransform。
        if (helper) { request.scale = {1, 1, 1}; request.tint = {1, 1, 1}; request.replaceableTexture.clear(); }
    } else if (doodad) request.tint = fields.DoodadTint(variation);
    if ((doodad || destructable) && !helper && ground.surfaceMaterials)
        request.surfaceMaterial = ground.surfaceMaterials->Find(placement.rawcode);
    // 只有单位与物品贴地；装饰物与可破坏物用摆放文件里的 z（游戏同样如此），有没有材质表都一样。
    if ((doodad || destructable) && !helper) {
        const auto& shape = fields.Shape();
        for (auto& axis : request.scale) axis *= shape.scale;
        if (shape.tilt) {
            request.groundTilt = shape.tilt;
            request.tilt = WorldPlacementTilt(request, ground);
        }
    }
    if (!doodad && !destructable) {
        const auto scale = unit ? fields.Value({"modelscale", "usca"}, 1) : fields.Value({"scale", "isca"}, 1);
        for (auto& axis : request.scale) axis = static_cast<float>(axis * std::clamp(scale, 0.01, 100.0));
        request.teamColor = static_cast<std::uint32_t>(std::clamp(teamColor >= 0 ? teamColor : owner, 0, 15));
        request.tint = unit ? fields.Tint({"red", "uclr"}, {"green", "uclg"}, {"blue", "uclb"})
            : fields.Tint({"colorr", "iclr"}, {"colorg", "iclg"}, {"colorb", "iclb"});
        // 单位按移动类型落地（UnitPresentation 已设定），物品站在地面上；原 Z 仍留在地图里。
        if (!unit) request.groundAnchor = Render::ModelGroundAnchor::Ground;
        request.position = WorldPlacementDisplayPosition(request, request.position, ground);
        if (unit) request.tilt = WorldPlacementTilt(request, ground);
    }
    return request;
}
void CaptureRow(const QtProject::EditorProject& project, ObjectFields& fields, const MapDocument& document,
    const MapData::PlacementId& id, WorldPlacementCapture& capture, bool retainUnresolved,
    const WorldPlacementGround& ground) {
    (void)project; // fields持有同一project父链查询，不重复构造目录。
    const MapData::PlacementTransform* placement = nullptr;
    std::optional<ObjectType> type;
    std::int32_t owner = 0, teamColor = -1, variation = 0;
    if (id.file == MapData::PlacementFile::Doodads) {
        const auto& item = document.Doodads()->doodads[id.index]; placement = &item; variation = item.variation;
        if (fields.Find(ObjectType::Destructable, id.rawcode)) type = ObjectType::Destructable;
        else if (fields.Find(ObjectType::Doodad, id.rawcode)) type = ObjectType::Doodad;
    } else {
        const auto& item = document.Units()->units[id.index]; placement = &item; owner = item.owner; teamColor = item.teamColor;
        if (item.rawcode == "sloc") return;
        if (fields.Find(ObjectType::Unit, id.rawcode)) type = ObjectType::Unit;
        else if (fields.Find(ObjectType::Item, id.rawcode)) type = ObjectType::Item;
    }
    ModelVariantPaths variant;
    auto request = type ? RequestFromFields(fields, *type, *placement, owner, teamColor, variation, ground, &variant) : std::nullopt;
    if (!request) {
        WorldUnresolvedPlacement row; row.owner = id; row.position = placement->position; row.objectType = type;
        if (!type) { row.reasonCode = "WORLD_OBJECT_DEFINITION_MISSING"; row.reason = "摆放rawcode在当前地图/原版目录中没有可解析物体定义。"; }
        else {
            const auto fact = fields.ModelFact(row.origins); row.modelPath = fact.value;
            if (fact.state == Services::PlacementFieldState::Opaque) { row.reasonCode = "WORLD_MODEL_FIELD_OPAQUE"; row.reason = fact.reason; }
            else if (fact.state == Services::PlacementFieldState::Unavailable) { row.reasonCode = "WORLD_MODEL_SOURCE_UNAVAILABLE"; row.reason = fact.reason; }
            else if (fact.state == Services::PlacementFieldState::Absent) { row.reasonCode = "WORLD_MODEL_FIELD_ABSENT"; row.reason = fact.reason; }
            else { row.reasonCode = "WORLD_MODEL_FIELD_EMPTY"; row.reason = "有效模型字段明确为空或无模型哨兵，未猜替代模型。"; }
        }
        Unresolved(capture, std::move(row));
        if (retainUnresolved) { capture.requests.push_back(Place(*placement, {})); capture.ids.push_back(id); }
        return;
    }
    if (*type == ObjectType::Unit) { ++capture.units; if (request->selection->heightPreviewApproximate) ++capture.flightHeightPreviewUnits; }
    else if (*type == ObjectType::Item) ++capture.items;
    else if (*type == ObjectType::Doodad) ++capture.doodads;
    else ++capture.destructibles;
    if (*type == ObjectType::Destructable) capture.presentations.push_back({static_cast<std::uint32_t>(capture.requests.size()),
        {*type, id.rawcode}, id, fields.Presentation()});
    if (!variant.base.empty())
        capture.variantFallbacks.push_back({static_cast<std::uint32_t>(capture.requests.size()), std::move(variant.variant), std::move(variant.base)});
    capture.requests.push_back(std::move(*request)); capture.ids.push_back(id);
}
} // namespace

void ResolveModelVariantFallbacks(std::span<const WorldModelVariant> variants, const Resources::ResourceResolver& resolver,
    ModelVariantFallbacks& decided) {
    std::map<std::string, std::optional<bool>, std::less<>> known;
    const auto exists = [&](const std::string& path) {
        const auto found = known.find(path);
        if (found != known.end()) return found->second;
        const auto located = resolver.Locate(path);
        std::optional<bool> state;
        if (located.Succeeded()) state = true;
        else if (!located.diagnostics.empty() && located.diagnostics.front().code == "RESOURCE_NOT_FOUND") state = false;
        known.emplace(path, state);
        return state;
    };
    for (const auto& item : variants) {
        const bool fallback = exists(item.variant) == std::optional<bool>(false) && exists(item.base) == std::optional<bool>(true);
        decided.insert_or_assign(item.variant, fallback ? item.base : std::string{});
    }
}

std::size_t ApplyModelVariantFallbacks(std::span<Render::ModelInstanceRequest> requests, std::span<const WorldModelVariant> variants,
    const ModelVariantFallbacks& fallbacks, std::vector<WorldModelVariant>* undecided) {
    std::size_t switched = 0;
    for (const auto& item : variants) {
        const auto found = fallbacks.find(item.variant);
        if (found == fallbacks.end()) { if (undecided) undecided->push_back(item); continue; }
        if (item.request >= requests.size()) continue;
        auto& request = requests[item.request];
        const auto& target = found->second.empty() ? item.variant : found->second;
        if (request.modelPath != target) { request.modelPath = target; ++switched; }
    }
    return switched;
}

WorldPlacementCapture CaptureWorldPlacements(const QtProject::EditorProject& project, const MapDocument& document,
    std::optional<MapData::PlacementFile> file, const WorldPlacementGround& ground) {
    WorldPlacementCapture capture; ObjectFields fields(project);
    if (!file || *file == MapData::PlacementFile::Doodads) {
        if (const auto& doodads = document.Doodads())
            for (std::uint32_t i = 0; i < doodads->doodads.size(); ++i)
                CaptureRow(project, fields, document, MapData::MakePlacementId(MapData::PlacementFile::Doodads, i, doodads->doodads[i]), capture, false, ground);
    }
    if (!file || *file == MapData::PlacementFile::Units) {
        if (const auto& units = document.Units())
            for (std::uint32_t i = 0; i < units->units.size(); ++i)
                CaptureRow(project, fields, document, MapData::MakePlacementId(MapData::PlacementFile::Units, i, units->units[i]), capture, false, ground);
    }
    return capture;
}
Result<WorldBuildingSplatCapture> CaptureWorldBuildingSplats(const QtProject::EditorProject& project,
    const MapDocument& document, const Services::WorldSelectionVersion& version) {
    WorldBuildingSplatCapture capture; capture.version = version;
    std::map<std::string, Services::BuildingSplatEffectiveFields> fieldsByRawcode;
    std::map<std::string, std::size_t> diagnosticByRawcode;
    ObjectFields fields(project);
    std::string identity;
    const auto part = [&](std::string_view value) { identity += std::to_string(value.size()) + ":" + std::string(value); };
    part(version.document.documentId); part(version.document.sourceSha256);
    part(std::to_string(version.document.generation)); part(std::to_string(version.document.revision));
    part(std::to_string(version.catalogRevision));
    if (const auto& units = document.Units()) for (std::uint32_t i = 0; i < units->units.size(); ++i) {
        const auto& unit = units->units[i];
        if (unit.rawcode == "sloc") continue;
        auto found = fieldsByRawcode.find(unit.rawcode);
        if (found == fieldsByRawcode.end()) {
            const auto type = PlacementType(project, unit.rawcode, ObjectType::Unit, ObjectType::Item);
            if (type == ObjectType::Item) continue;
            Services::BuildingSplatEffectiveFields effective;
            if (type == ObjectType::Unit && fields.Find(ObjectType::Unit, unit.rawcode)) effective = fields.BuildingSplat();
            else effective.reason = "单位/物品物编身份未知或歧义；未猜uubs。";
            WorldBuildingSplatCapture::FieldDiagnostic diagnostic; diagnostic.rawcode = unit.rawcode;
            if (type == ObjectType::Unit && fields.Find(ObjectType::Unit, unit.rawcode))
                diagnostic.uubs = fields.FieldFact("uubs", {"uubs", "ubersplat"}, diagnostic.origins);
            else diagnostic.uubs.reason = effective.reason;
            diagnostic.configuration = effective.configuration;
            if (effective.configuration == Services::BuildingSplatConfiguration::NotApplicableToNonBuilding) {
                diagnostic.applicabilityReason = effective.reason;
                for (const auto& origin : effective.origins) diagnostic.applicabilityOrigins.push_back({origin.field,
                    origin.objectRawcode, origin.sourceId, origin.sourcePath, origin.byteOffset});
            }
            diagnosticByRawcode.emplace(unit.rawcode, capture.fieldDiagnostics.size());
            capture.fieldDiagnostics.push_back(std::move(diagnostic));
            found = fieldsByRawcode.emplace(unit.rawcode, std::move(effective)).first;
        }
        ++capture.fieldDiagnostics[diagnosticByRawcode.at(unit.rawcode)].placements;
        Services::BuildingSplatUnitInput input;
        input.owner = MapData::MakePlacementId(MapData::PlacementFile::Units, i, unit);
        input.version = version; input.position = unit.position; input.fields = found->second;
        part(std::to_string(input.owner.index)); part(input.owner.rawcode); part(std::to_string(input.owner.creationId));
        for (const auto value : input.position) part(std::to_string(std::bit_cast<std::uint32_t>(value)));
        part(input.fields.complete ? "1" : "0"); part(input.fields.uubs); part(input.fields.reason);
        part(std::to_string(static_cast<unsigned>(input.fields.configuration)));
        for (const auto value : input.fields.tint) part(std::to_string(value));
        for (const auto& origin : input.fields.origins) {
            part(origin.field); part(origin.objectRawcode); part(origin.sourceId); part(origin.sourcePath);
            part(origin.byteOffset ? std::to_string(*origin.byteOffset) : "unknown-offset");
        }
        capture.units.push_back(std::move(input));
    }
    auto hashed = Sha256Text(identity);
    if (!hashed.Succeeded()) return {std::nullopt, std::move(hashed.diagnostics)};
    capture.inputIdentity = std::move(*hashed.value);
    return Result<WorldBuildingSplatCapture>::Success(std::move(capture));
}
Result<WorldPlacementCapture> CapturePlacementRows(const QtProject::EditorProject& project, const MapDocument& document,
    std::span<const MapData::PlacementId> rows, bool retainUnresolved, const WorldPlacementGround& ground) {
    WorldPlacementCapture capture; ObjectFields fields(project);
    constexpr std::size_t budget = 64ull * 1024 * 1024;
    if (rows.size() > budget / (sizeof(Render::ModelInstanceRequest) + sizeof(MapData::PlacementId)))
        return Result<WorldPlacementCapture>::Failure("World.Placement", "WORLD_PLACEMENT_QUERY_BUDGET", "指定摆放行查询超过实际载荷预算。");
    for (const auto& id : rows) {
        auto source = MapData::FindPlacement(document, id);
        if (!source.Succeeded()) return {std::nullopt, std::move(source.diagnostics)};
        CaptureRow(project, fields, document, id, capture, retainUnresolved, ground);
    }
    return Result<WorldPlacementCapture>::Success(std::move(capture));
}
std::optional<Render::ModelInstanceRequest> CapturePlacementPreview(const QtProject::EditorProject& project, ObjectType type,
    const MapData::PlacementTransform& placement, std::int32_t owner, WorldPlacementPresentationCandidate* presentation,
    const WorldPlacementGround& ground, std::vector<WorldModelVariant>* variants) {
    ObjectFields fields(project);
    if (!fields.Find(type, placement.rawcode)) return std::nullopt;
    ModelVariantPaths chosen;
    auto request = RequestFromFields(fields, type, placement, type == ObjectType::Item ? 15 : owner, -1, placement.variation, ground, &chosen);
    if (request && variants && !chosen.base.empty()) {
        variants->push_back({0, chosen.variant, chosen.base});
        // 其余几种变化一起判定，换一种时不用再等
        const auto model = ModelField(fields, type).value_or(std::string{});
        const auto count = PlacementVariationCount(project, type, placement.rawcode);
        for (std::uint32_t variation = 0; count > 1 && variation < count; ++variation)
            if (auto path = Render::MdxModelFile(model, variation, count); path != chosen.variant)
                variants->push_back({WorldModelVariant::kNoRequest, std::move(path), chosen.base});
    }
    if (request) {
        request->previewGhost = true; request->surfaceMaterial.reset();
        if (presentation && type == ObjectType::Destructable)
            *presentation = {0, {type, placement.rawcode}, {}, fields.Presentation()};
    }
    return request;
}

std::uint32_t PlacementVariationCount(const QtProject::EditorProject& project, ObjectType type, const std::string& rawcode) {
    ObjectFields fields(project);
    if (!fields.Find(type, rawcode)) return 1;
    return static_cast<std::uint32_t>(std::clamp(VariationField(fields, type), 1.0, 64.0));
}

std::variant<MapData::UnitPlacement, MapData::DoodadPlacement> MakeNewPlacement(
    ObjectData::ObjectType type, const std::string& rawcode, std::int32_t owner, const std::array<float, 3>& position) {
    return Services::MakeDefaultPlacement(type, rawcode, owner, position);
}

} // namespace War3Map::Modules
