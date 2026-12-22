// 一次改很多对象。逐个用 SetModification 改时，每加一行都要把后面所有行往后挪一次，几百个对象就要好几秒；
// 这里把每个对象的那几行单独取出来改，改完一起放回，行号只重排一遍。
#include "War3MapCore/ObjectData/LniObjectCodec.h"

#include <algorithm>
#include <iterator>
#include <numeric>
#include <optional>
#include <unordered_map>

namespace War3Map::ObjectData {

std::vector<ObjectKey> LniObjectDocument::EditObjects(std::span<const ObjectKey> keys, const SingleObjectEdit& edit) {
    if (!structurallySafe_) return {keys.begin(), keys.end()};
    // 一个对象占从自己的节头到下一个节头之前的行。
    struct Section {
        std::size_t begin = 0, end = 0;
        std::optional<std::vector<SourceLine>> edited; // 有值时代替原来那几行，行号从 0 数
        bool rebuilt = false, gone = false;
    };
    const std::size_t original = objects_.size();
    std::vector<Section> sections(original);
    std::vector<std::size_t> order(original);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::sort(order, {}, [&](std::size_t index) { return objects_[index].sectionLine; });
    for (std::size_t i = 0; i < original; ++i) {
        auto& section = sections[order[i]];
        section.begin = objects_[order[i]].sectionLine;
        section.end = i + 1 < original ? objects_[order[i + 1]].sectionLine : lines_.size();
    }
    std::unordered_map<std::string, std::size_t> known;
    known.reserve(original + keys.size());
    for (std::size_t i = 0; i < original; ++i) known.emplace(objects_[i].key.rawcode, i);
    const auto shift = [](ObjectRecord& record, std::size_t from, std::size_t to) {
        record.sectionLine = record.sectionLine - from + to;
        for (auto& field : record.modifications) field.sourceLine = field.sourceLine - from + to;
    };

    std::vector<ObjectKey> refused;
    bool changed = false;
    for (std::size_t at = 0; at < keys.size(); ++at) {
        const auto key = keys[at];
        if (key.type != type_) { refused.push_back(key); continue; }
        const auto found = known.find(key.rawcode);
        LniObjectDocument single;
        single.type_ = type_;
        single.preferredLineEnding_ = preferredLineEnding_;
        if (found != known.end()) {
            const auto& section = sections[found->second];
            if (section.edited) single.lines_ = *section.edited;
            else single.lines_.assign(lines_.begin() + static_cast<std::ptrdiff_t>(section.begin), lines_.begin() + static_cast<std::ptrdiff_t>(section.end));
            single.objects_.push_back(objects_[found->second]);
            if (!section.edited) shift(single.objects_.front(), section.begin, 0);
            single.savedCreated_.push_back(key.rawcode); // 借它当记号：被删过一次就会消失，哪怕随后又用同一编号新建
        }
        if (const auto marks = fieldEdits_.find(key.rawcode); marks != fieldEdits_.end()) single.fieldEdits_.insert(*marks);
        if (!edit(single, key, at) || single.objects_.size() > 1 || (!single.objects_.empty() && single.objects_.front().key != key)) { refused.push_back(key); continue; }
        const bool removed = found != known.end() && single.savedCreated_.empty();
        if (found == known.end() && single.objects_.empty()) continue; // 本来就没有
        changed = true;
        if (removed) ForgetObject(key.rawcode);
        if (auto marks = single.fieldEdits_.extract(key.rawcode)) fieldEdits_.insert_or_assign(key.rawcode, std::move(marks.mapped()));
        else fieldEdits_.erase(key.rawcode);
        if (single.objects_.empty()) {
            sections[found->second].gone = true;
            objects_[found->second].key.rawcode.clear(); // 后面的按编号查找不能再找到它
            known.erase(found);
            continue;
        }
        std::size_t index = objects_.size();
        if (found == known.end()) {
            objects_.emplace_back();
            sections.emplace_back();
            order.push_back(index);
            known.emplace(key.rawcode, index);
        } else index = found->second;
        objects_[index] = std::move(single.objects_.front());
        sections[index].edited = std::move(single.lines_);
        sections[index].rebuilt = sections[index].rebuilt || removed;
    }
    if (!changed) return refused;

    std::vector<SourceLine> lines;
    lines.reserve(lines_.size() + 8 * keys.size());
    const auto take = [&](std::vector<SourceLine>& from, std::size_t begin, std::size_t end) {
        lines.insert(lines.end(), std::make_move_iterator(from.begin() + static_cast<std::ptrdiff_t>(begin)), std::make_move_iterator(from.begin() + static_cast<std::ptrdiff_t>(end)));
    };
    const auto blank = [&] {
        SourceLine line;
        line.kind = LineKind::Blank;
        line.ending = preferredLineEnding_;
        lines.push_back(std::move(line));
    };
    take(lines_, 0, original ? sections[order.front()].begin : lines_.size());
    bool afterRebuilt = false;
    for (const auto index : order) {
        auto& section = sections[index];
        if (section.gone) continue;
        if (!lines.empty() && lines.back().ending.empty()) lines.back().ending = preferredLineEnding_; // 原来的最后一行可能没有换行
        if (!lines.empty() && (index >= original || (afterRebuilt && lines.back().kind != LineKind::Blank))) blank();
        shift(objects_[index], section.edited ? 0 : section.begin, lines.size());
        if (section.edited) take(*section.edited, 0, section.edited->size()); else take(lines_, section.begin, section.end);
        afterRebuilt = section.rebuilt;
    }
    std::vector<ObjectRecord> kept;
    kept.reserve(objects_.size());
    for (std::size_t i = 0; i < objects_.size(); ++i) if (!sections[i].gone) kept.push_back(std::move(objects_[i]));
    objects_ = std::move(kept);
    lines_ = std::move(lines);
    return refused;
}

} // namespace War3Map::ObjectData
