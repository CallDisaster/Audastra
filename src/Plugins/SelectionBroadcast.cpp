#include "War3MapCore/Plugins/SelectionBroadcast.h"

#include <algorithm>
#include <utility>

namespace War3Map::Plugins {

Status SelectionBroadcast::DefineEvents() {
    EventRecord record;
    record.id = std::string(kChangedEvent);
    record.contract = "1.0.0";
    record.fields = {{"module", EventFieldType::String},
        {"kind", EventFieldType::String},
        {"container", EventFieldType::String},
        {"ids", EventFieldType::StringList},
        {"count", EventFieldType::Integer}};
    return events_.Define(std::move(record));
}

const SelectionRecord* SelectionBroadcast::Find(std::string_view module) const {
    const auto found = std::lower_bound(selections_.begin(), selections_.end(), module,
        [](const SelectionRecord& record, std::string_view key) { return record.module < key; });
    return found != selections_.end() && found->module == module ? &*found : nullptr;
}

bool SelectionBroadcast::Report(SelectionRecord selection) {
    if (selection.module.empty()) return false;
    if (selection.count < selection.ids.size()) selection.count = selection.ids.size();
    if (selection.ids.size() > kMaxIds) selection.ids.resize(kMaxIds);
    const auto position = std::lower_bound(selections_.begin(), selections_.end(), selection.module,
        [](const SelectionRecord& record, const std::string& key) { return record.module < key; });
    const bool known = position != selections_.end() && position->module == selection.module;
    if (known && *position == selection) return false;
    // 没报过、这次又是空选中：记下来但不广播（模块刚建好时都会报一次“什么都没选”）。
    const bool silent = !known && selection.kind.empty() && selection.container.empty() && selection.ids.empty()
        && selection.count == 0;
    std::vector<EventField> fields;
    if (!silent) {
        fields = {EventField::Text("module", selection.module),
            EventField::Text("kind", selection.kind),
            EventField::Text("container", selection.container),
            EventField::List("ids", selection.ids),
            EventField::Number("count", static_cast<std::int64_t>(selection.count))};
    }
    // 先记下再发：处理函数里读到的已经是新的选中。
    if (known) *position = std::move(selection);
    else selections_.insert(position, std::move(selection));
    if (silent) return false;
    ++revision_;
    (void)events_.Publish(kChangedEvent, std::move(fields));
    return true;
}

} // namespace War3Map::Plugins
