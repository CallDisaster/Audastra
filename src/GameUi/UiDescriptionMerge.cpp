#include "War3MapCore/GameUi/UiDescriptionMerge.h"

#include "War3MapCore/GameUi/UiDescriptionEdit.h"
#include "War3MapCore/Text/TextUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>

// 合并在描述的规范 JSON 上按编号进行，最后整份交给严格读取器：以后加的字段不用再改这里。
namespace War3Map::GameUi {
namespace {
using Json = nlohmann::ordered_json;
using Ids = std::vector<std::string>;
using Clash = UiDescriptionMerge::Clash;

const Json& None() { static const Json none; return none; }
const Json& At(const Json& object, const std::string& key) {
    if (!object.is_object()) return None();
    const auto found = object.find(key);
    return found == object.end() ? None() : *found;
}
std::string IdOf(const Json& row) {
    for (const char* key : {"id", "frame", "name"}) if (const auto& id = At(row, key); id.is_string()) return id.get<std::string>();
    return {};
}
bool Contains(const Ids& list, const std::string& id) { return std::ranges::find(list, id) != list.end(); }

// 一列有编号的内容。
struct Table {
    Ids order;
    std::map<std::string, const Json*> rows;
    explicit Table(const Json& list) {
        if (list.is_array()) for (const auto& row : list) { order.push_back(IdOf(row)); rows.emplace(order.back(), &row); }
    }
    [[nodiscard]] const Json& Row(const std::string& id) const { const auto found = rows.find(id); return found == rows.end() ? None() : *found->second; }
};

// 框架树拆开：每个框架自己的内容、父框架（顶层为空）和子框架的次序。
struct Frames {
    std::map<std::string, Json> own;
    std::map<std::string, std::string> parent;
    std::map<std::string, Ids> children;
    std::set<std::string> used; // 新加或改过的事件、状态里提到的框架
    Frames(const Json& start, const Json& description) {
        Add(At(description, "frames"), {});
        const auto note = [&](const Json& before, const Json& now) {
            const Table old(before), rows(now);
            for (const auto& id : rows.order) if (const auto& frame = At(rows.Row(id), "frame"); frame.is_string() && old.Row(id) != rows.Row(id)) used.insert(frame.get<std::string>());
        };
        note(At(start, "events"), At(description, "events"));
        const Table before(At(start, "states")), states(At(description, "states"));
        for (const auto& id : states.order) note(At(before.Row(id), "set"), At(states.Row(id), "set"));
    }
    void Add(const Json& list, const std::string& above) {
        if (!list.is_array()) return;
        for (const auto& frame : list) {
            const auto id = IdOf(frame);
            auto fields = frame;
            fields.erase("children");
            own[id] = std::move(fields);
            parent[id] = above;
            children[above].push_back(id);
            Add(At(frame, "children"), id);
        }
    }
    [[nodiscard]] const Json& Own(const std::string& id) const { const auto found = own.find(id); return found == own.end() ? None() : found->second; }
    [[nodiscard]] Ids Below(const std::string& id) const { const auto found = children.find(id); return found == children.end() ? Ids{} : found->second; }
};

// 次序：没调过次序的一边听另一边的，都调过就照 first；另一边多出来的跟在它原来的前一个后面。
template <class Keep> Ids Order(const Ids& base, const Ids& first, const Ids& second, Keep keep) {
    const auto shared = [](const Ids& list, const Ids& other) {
        Ids out;
        for (const auto& id : list) if (Contains(other, id)) out.push_back(id);
        return out;
    };
    const bool moved = shared(first, base) != shared(base, first);
    const auto &lead = moved ? first : second, &rest = moved ? second : first;
    Ids out;
    for (const auto& id : lead) if (keep(id)) out.push_back(id);
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (!keep(rest[i]) || Contains(out, rest[i])) continue;
        auto at = out.begin();
        for (auto before = i; before-- > 0;)
            if (const auto found = std::ranges::find(out, rest[before]); found != out.end()) { at = found + 1; break; }
        out.insert(at, rest[i]);
    }
    return out;
}

class Merger {
public:
    explicit Merger(bool keepValues) : keepValues_(keepValues) {}
    std::vector<Clash> clashes;

    [[nodiscard]] Json Description(const Json& base, const Json& first, const Json& second) {
        auto out = Fields(base, first, second, {}, {"values", "frames", "states", "events", "simulation", "origins"});
        const auto put = [&](const char* key, Json value) { if (!value.empty()) out[key] = std::move(value); };
        const auto rows = [&](const char* key) {
            return Rows(At(base, key), At(first, key), At(second, key), [this](const auto& b, const auto& f, const auto& s, const std::string& id) { return Fields(b, f, s, id); });
        };
        put("origins", rows("origins"));
        put("values", Rows(At(base, "values"), At(first, "values"), At(second, "values"),
            [this](const auto& b, const auto& f, const auto& s, const std::string& id) { return Fields(b, f, s, id); }, keepValues_));
        put("frames", MergeFrames(Frames(base, base), Frames(base, first), Frames(base, second)));
        put("states", WithoutLost(Rows(At(base, "states"), At(first, "states"), At(second, "states"), [this](const auto& b, const auto& f, const auto& s, const std::string& id) {
            auto state = Fields(b, f, s, id, {"set"});
            auto set = Rows(At(b, "set"), At(f, "set"), At(s, "set"), [&](const auto& b1, const auto& f1, const auto& s1, const std::string&) { return Fields(b1, f1, s1, id); });
            if (!set.empty()) state["set"] = std::move(set);
            return state;
        })));
        put("events", WithoutLost(rows("events")));
        const auto section = [&](const char* key) { return std::array{&At(At(base, "simulation"), key), &At(At(first, "simulation"), key), &At(At(second, "simulation"), key)}; };
        Json simulation = Json::object();
        const auto timers = section("timers"), values = section("values");
        if (auto merged = Rows(*timers[0], *timers[1], *timers[2], [this](const auto& b, const auto& f, const auto& s, const std::string& id) { return Fields(b, f, s, id); }); !merged.empty())
            simulation["timers"] = std::move(merged);
        if (auto merged = Fields(*values[0], *values[1], *values[2], {}); !merged.empty()) simulation["values"] = std::move(merged);
        put("simulation", std::move(simulation));
        return out;
    }

private:
    void Clashed(const std::string& id, const std::string& field) {
        if (std::ranges::none_of(clashes, [&](const auto& known) { return known.id == id && known.field == field; })) clashes.push_back({id, field});
    }
    template <class T> const T& Pick(const T& base, const T& first, const T& second, const std::string& id, const std::string& field) {
        if (second == base || second == first) return first;
        if (first == base) return second;
        Clashed(id, field);
        return first;
    }
    Json Fields(const Json& base, const Json& first, const Json& second, const std::string& id, const std::set<std::string>& except = {}) {
        std::set<std::string> keys;
        for (const auto* side : {&base, &first, &second}) if (side->is_object()) for (const auto& item : side->items()) if (!except.contains(item.key())) keys.insert(item.key());
        Json out = Json::object();
        for (const auto& key : keys)
            if (const auto& value = Pick(At(base, key), At(first, key), At(second, key), id.empty() ? key : id, key); !value.is_null()) out[key] = value;
        return out;
    }
    template <class Row> Json Rows(const Json& base, const Json& first, const Json& second, Row row, bool keepDeleted = false) {
        const Table b(base), f(first), s(second);
        std::map<std::string, Json> kept;
        const auto merge = [&](const std::string& id) {
            const auto &was = b.Row(id), &mine = f.Row(id), &other = s.Row(id);
            if (!mine.is_null() && !other.is_null()) kept[id] = row(was, mine, other, id);
            else if (was.is_null() || keepDeleted) kept[id] = mine.is_null() ? other : mine;
            else if (mine.is_null() ? other != was : mine != was) { // 一边删掉、另一边改过
                Clashed(id, {});
                if (!mine.is_null()) kept[id] = mine;
            }
        };
        for (const auto& id : f.order) merge(id);
        for (const auto& id : s.order) if (!f.rows.contains(id)) merge(id);
        Json out = Json::array();
        for (const auto& id : Order(b.order, f.order, s.order, [&](const auto& one) { return kept.contains(one); })) out.push_back(std::move(kept.at(id)));
        return out;
    }

    Json MergeFrames(const Frames& base, const Frames& first, const Frames& second) {
        std::map<std::string, Json> own;
        std::map<std::string, std::string> parent;
        const auto changed = [&](const Frames& side, const std::string& id) {
            return side.own.at(id) != base.own.at(id) || side.parent.at(id) != base.parent.at(id) || side.used.contains(id);
        };
        for (const auto& [id, fields] : first.own) {
            const bool known = base.own.contains(id);
            if (second.own.contains(id)) {
                own[id] = Fields(base.Own(id), fields, second.own.at(id), id);
                parent[id] = Pick(known ? base.parent.at(id) : first.parent.at(id), first.parent.at(id), second.parent.at(id), id, "parent");
            } else if (!known || changed(first, id)) {
                own[id] = fields;
                parent[id] = first.parent.at(id);
                if (known) Clashed(id, {});
            }
        }
        for (const auto& [id, fields] : second.own) {
            if (first.own.contains(id)) continue;
            if (base.own.contains(id)) { if (changed(second, id)) Clashed(id, {}); continue; }
            own[id] = fields;
            parent[id] = second.parent.at(id);
        }

        // 缺的补回来：还用得着的框架（当父框架，或被锚点指着）只要 first 那边有就留下；没有的，用到它的那一处改回 first 的，
        // first 那边也没有这一处就不要了。每一步都更靠近 first，所以一定停得下来。
        const auto repair = [&] {
            for (auto& [id, fields] : own) {
                const bool ours = first.own.contains(id);
                const auto missing = [&](const std::string other, const std::string& field, auto&& revert) {
                    if (own.contains(other)) return false;
                    if (first.own.contains(other)) {
                        own[other] = first.own.at(other);
                        parent[other] = first.parent.at(other);
                        Clashed(other, {});
                    } else if (ours) { revert(); Clashed(id, field); }
                    else { const auto gone = id; Clashed(gone, {}); parent.erase(gone); own.erase(gone); }
                    return true;
                };
                if (const auto above = parent.at(id); !above.empty() && missing(above, "parent", [&] { parent[id] = first.parent.at(id); })) return true;
                if (const auto& anchors = At(fields, "anchors"); anchors.is_array())
                    for (const auto& anchor : anchors) {
                        const auto& to = At(anchor, "to");
                        const auto target = to.is_string() ? to.get<std::string>() : std::string();
                        if (target.empty() || target == "screen" || target.starts_with("game:")) continue;
                        if (missing(target, "anchors", [&] {
                                if (const auto& start = At(first.own.at(id), "anchors"); start.is_null()) fields.erase("anchors");
                                else fields["anchors"] = Json(start);
                            })) return true;
                    }
                // 两边各把一个放进另一个里，会接成一圈。
                Ids path{id};
                for (auto above = parent.at(id); !above.empty() && own.contains(above); above = parent.at(above)) {
                    const auto loop = std::ranges::find(path, above);
                    if (loop == path.end()) { path.push_back(above); continue; }
                    for (auto one = loop; one != path.end(); ++one)
                        if (first.own.contains(*one) && parent.at(*one) != first.parent.at(*one)) { parent[*one] = first.parent.at(*one); Clashed(*one, "parent"); }
                    return true;
                }
            }
            return false;
        };
        while (repair()) {}

        for (const auto* side : {&base, &first, &second}) for (const auto& [id, fields] : side->own) if (!own.contains(id)) lost_.insert(id);
        const auto build = [&](const auto& self, const std::string& above) -> Json {
            Json list = Json::array();
            for (const auto& id : Order(base.Below(above), first.Below(above), second.Below(above), [&](const auto& one) { const auto at = parent.find(one); return at != parent.end() && at->second == above; })) {
                auto frame = std::move(own.at(id));
                if (auto children = self(self, id); !children.empty()) frame["children"] = std::move(children);
                list.push_back(std::move(frame));
            }
            return list;
        };
        return build(build, {});
    }
    // 框架没了，状态里对它的改动和它的事件也一起去掉，和编辑器里删除框架一样。
    Json WithoutLost(Json rows) {
        std::erase_if(rows.get_ref<Json::array_t&>(), [&](const auto& row) { const auto& frame = At(row, "frame"); return frame.is_string() && lost_.contains(frame.template get<std::string>()); });
        for (auto& row : rows) if (row.contains("set")) if (row["set"] = WithoutLost(std::move(row["set"])); row["set"].empty()) row.erase("set");
        return rows;
    }

    bool keepValues_ = false;
    std::set<std::string> lost_; // 合完以后没有了的框架
};

// 两边新建了编号相同、内容不同的：second 那个换一个编号，它里面用到的地方一起改。
class Renamer {
public:
    Renamer(const Json& base, const Json& first, const Json& second) {
        for (const auto* side : {&base, &first, &second}) Collect(*side);
    }
    std::vector<std::pair<std::string, std::string>> renamed;

    [[nodiscard]] std::string Fresh(const std::string& id) {
        auto stem = id;
        while (stem.size() > 1 && stem.back() >= '0' && stem.back() <= '9') stem.pop_back();
        if (stem.size() > 56) stem.resize(56);
        for (int number = 2;; ++number)
            if (auto next = stem + std::to_string(number); used_.insert(Text::LowerAscii(next)).second) { renamed.emplace_back(id, next); return next; }
    }

private:
    void Collect(const Json& value) {
        if (value.is_object()) if (const auto& id = At(value, "id"); id.is_string()) used_.insert(Text::LowerAscii(id.get<std::string>()));
        if (value.is_structured()) for (const auto& item : value) Collect(item);
    }
    std::set<std::string> used_;
};
Json Parsed(const UiDescription& description) { return Json::parse(SerializeUiDescription(description)); }
} // namespace

std::optional<UiDescriptionMerge> MergeUiDescriptions(const UiDescription& base, const UiDescription& first, const UiDescription& second) {
    const auto start = Parsed(base), theirs = Parsed(first);
    auto own = Parsed(second);
    Renamer names(start, theirs, own);

    Json edits = Json::array();
    const Frames f0(start, start), f1(start, theirs), f2(start, own);
    for (const auto& [id, fields] : f2.own)
        if (!f0.own.contains(id) && f1.own.contains(id) && f1.own.at(id) != fields) edits.push_back({{"op", "set_frame"}, {"frame", id}, {"fields", {{"id", names.Fresh(id)}}}});
    const Table v0(At(start, "values")), v1(At(theirs, "values")), v2(At(own, "values"));
    for (const auto& id : v2.order)
        if (!v0.rows.contains(id) && v1.rows.contains(id) && v1.Row(id) != v2.Row(id)) edits.push_back({{"op", "rename_value"}, {"from", id}, {"to", names.Fresh(id)}});
    if (!edits.empty()) {
        const auto moved = ApplyUiEdits(second, edits.dump());
        if (!moved.Succeeded()) return std::nullopt;
        own = Parsed(*moved.value);
    }
    // 状态、事件和计时器的编号在描述里没有别的地方用到。
    const auto rename = [&](const Json& before, const Json& other, Json* rows) {
        if (!rows || !rows->is_array()) return;
        const Table b(before), o(other);
        for (auto& row : *rows)
            if (const auto id = IdOf(row); !b.rows.contains(id) && o.rows.contains(id) && o.Row(id) != row) row["id"] = names.Fresh(id);
    };
    for (const char* key : {"states", "events"}) rename(At(start, key), At(theirs, key), own.contains(key) ? &own[key] : nullptr);
    if (own.contains("simulation") && own["simulation"].contains("timers"))
        rename(At(At(start, "simulation"), "timers"), At(At(theirs, "simulation"), "timers"), &own["simulation"]["timers"]);

    // 数值被一边删掉、另一边新用上时第一遍读不通过：再来一遍，两边还有的数值都留下。
    for (const bool keepValues : {false, true}) {
        Merger merger(keepValues);
        auto merged = ParseUiDescription(merger.Description(start, theirs, own).dump());
        if (merged.Succeeded()) return UiDescriptionMerge{std::move(*merged.value), std::move(merger.clashes), std::move(names.renamed)};
    }
    return std::nullopt;
}

} // namespace War3Map::GameUi
