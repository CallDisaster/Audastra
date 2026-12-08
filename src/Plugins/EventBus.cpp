#include "War3MapCore/Plugins/EventBus.h"

#include "War3MapCore/Plugins/ServiceTable.h"
#include "War3MapCore/Plugins/SlotRegistry.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace War3Map::Plugins {
namespace {

// 字段名：小写字母开头，只有小写字母、数字和下划线。
bool IsFieldName(std::string_view text) {
    if (text.empty() || text.size() > 48) return false;
    const auto ok = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; };
    return text.front() >= 'a' && text.front() <= 'z' && std::all_of(text.begin(), text.end(), ok);
}

EventFieldType TypeOf(const EventValue& value) {
    return static_cast<EventFieldType>(value.index());
}

// 送达顺序：core 在前，其余按插件 id；同一来源按订阅号。
bool Before(const std::string& leftPlugin, std::uint64_t leftId, const std::string& rightPlugin, std::uint64_t rightId) {
    const bool leftCore = leftPlugin == "core";
    const bool rightCore = rightPlugin == "core";
    if (leftCore != rightCore) return leftCore;
    if (leftPlugin != rightPlugin) return leftPlugin < rightPlugin;
    return leftId < rightId;
}

} // namespace

std::string_view EventFieldTypeName(EventFieldType type) {
    switch (type) {
    case EventFieldType::String: return "string";
    case EventFieldType::Integer: return "integer";
    case EventFieldType::Boolean: return "boolean";
    case EventFieldType::StringList: return "string_list";
    }
    return "string";
}

EventField EventField::Text(std::string name, std::string value) {
    return EventField{std::move(name), EventValue(std::in_place_type<std::string>, std::move(value))};
}

EventField EventField::Number(std::string name, std::int64_t value) {
    return EventField{std::move(name), EventValue(std::in_place_type<std::int64_t>, value)};
}

EventField EventField::Flag(std::string name, bool value) {
    return EventField{std::move(name), EventValue(std::in_place_type<bool>, value)};
}

EventField EventField::List(std::string name, std::vector<std::string> values) {
    return EventField{std::move(name), EventValue(std::in_place_type<std::vector<std::string>>, std::move(values))};
}

const EventValue* Event::Find(std::string_view name) const {
    for (const auto& field : fields) {
        if (field.name == name) return &field.value;
    }
    return nullptr;
}

std::string Event::Text(std::string_view name) const {
    const EventValue* value = Find(name);
    const auto* text = value ? std::get_if<std::string>(value) : nullptr;
    return text ? *text : std::string();
}

std::int64_t Event::Number(std::string_view name) const {
    const EventValue* value = Find(name);
    const auto* number = value ? std::get_if<std::int64_t>(value) : nullptr;
    return number ? *number : 0;
}

bool Event::Flag(std::string_view name) const {
    const EventValue* value = Find(name);
    const auto* flag = value ? std::get_if<bool>(value) : nullptr;
    return flag ? *flag : false;
}

std::vector<std::string> Event::List(std::string_view name) const {
    const EventValue* value = Find(name);
    const auto* list = value ? std::get_if<std::vector<std::string>>(value) : nullptr;
    return list ? *list : std::vector<std::string>();
}

const EventRecord* EventBus::Find(std::string_view event) const {
    const auto found = std::lower_bound(events_.begin(), events_.end(), event,
        [](const EventRecord& record, std::string_view key) { return record.id < key; });
    return found != events_.end() && found->id == event ? &*found : nullptr;
}

Status EventBus::Define(EventRecord record) {
    if (!IsValidSlotId(record.id))
        return Status::Failure("Plugins", "EVENT_ID_INVALID", "事件 id“" + record.id + "”的写法不对。");
    if (!IsValidContractVersion(record.contract))
        return Status::Failure("Plugins", "EVENT_CONTRACT_INVALID",
            "事件“" + record.id + "”的契约版本“" + record.contract + "”要写成三段数字。");
    for (std::size_t i = 0; i < record.fields.size(); ++i) {
        const auto& name = record.fields[i].name;
        const auto same = [&name](const EventFieldRecord& other) { return other.name == name; };
        if (!IsFieldName(name)
            || std::any_of(record.fields.begin(), record.fields.begin() + static_cast<std::ptrdiff_t>(i), same))
            return Status::Failure("Plugins", "EVENT_FIELD_INVALID", "事件“" + record.id + "”的字段名写法不对或有重复。");
    }
    if (Find(record.id))
        return Status::Failure("Plugins", "EVENT_DUPLICATE", "事件“" + record.id + "”重复定义。");
    const auto position = std::lower_bound(events_.begin(), events_.end(), record.id,
        [](const EventRecord& existing, const std::string& key) { return existing.id < key; });
    events_.insert(position, std::move(record));
    return Status::Ok();
}

Status EventBus::Subscribe(std::string_view event, std::string pluginId, Handler handler, Subscription* subscription) {
    if (!Find(event))
        return Status::Failure("Plugins", "EVENT_UNKNOWN", "没有“" + std::string(event) + "”这个事件。");
    if (pluginId.empty() || !handler)
        return Status::Failure("Plugins", "EVENT_SUBSCRIBER_INVALID",
            "订阅“" + std::string(event) + "”时没有写来源或没有给处理函数。");
    Subscriber subscriber{nextSubscription_++, std::move(pluginId), std::string(event), std::move(handler)};
    if (subscription) *subscription = subscriber.id;
    const auto position = std::upper_bound(subscribers_.begin(), subscribers_.end(), subscriber,
        [](const Subscriber& left, const Subscriber& right) { return Before(left.pluginId, left.id, right.pluginId, right.id); });
    subscribers_.insert(position, std::move(subscriber));
    return Status::Ok();
}

void EventBus::Unsubscribe(Subscription subscription) {
    std::erase_if(subscribers_, [subscription](const Subscriber& subscriber) { return subscriber.id == subscription; });
}

void EventBus::RemovePlugin(std::string_view pluginId) {
    std::erase_if(subscribers_, [pluginId](const Subscriber& subscriber) { return subscriber.pluginId == pluginId; });
}

bool EventBus::IsSubscribed(Subscription subscription) const {
    return std::any_of(subscribers_.begin(), subscribers_.end(),
        [subscription](const Subscriber& subscriber) { return subscriber.id == subscription; });
}

Status EventBus::Publish(std::string_view eventId, std::vector<EventField> fields) {
    const EventRecord* record = Find(eventId);
    if (!record)
        return Status::Failure("Plugins", "EVENT_UNKNOWN", "没有“" + std::string(eventId) + "”这个事件。");
    bool matches = fields.size() == record->fields.size();
    for (std::size_t i = 0; matches && i < fields.size(); ++i)
        matches = fields[i].name == record->fields[i].name && TypeOf(fields[i].value) == record->fields[i].type;
    if (!matches)
        return Status::Failure("Plugins", "EVENT_FIELDS_MISMATCH",
            "发出“" + std::string(eventId) + "”时给的字段和契约对不上（名字、顺序、类型都要一致）。");

    pending_.push_back(Event{std::string(eventId), std::move(fields), ++sequence_});
    // 处理函数里发的：排在后面，由最外层那次调用送。
    if (dispatching_) return Status::Ok();

    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{dispatching_};
    dispatching_ = true;
    while (!pending_.empty()) {
        const Event current = std::move(pending_.front());
        pending_.pop_front();
        // 先记下这一刻的订阅：处理函数里的订阅、退订对正在送的这一个不生效；已经退订的不再调用。
        std::vector<std::pair<Subscription, Handler>> targets;
        for (const auto& subscriber : subscribers_) {
            if (subscriber.event == current.id) targets.emplace_back(subscriber.id, subscriber.handler);
        }
        for (const auto& [id, handler] : targets) {
            if (IsSubscribed(id)) handler(current);
        }
    }
    return Status::Ok();
}

std::vector<std::string> EventBus::Subscribers(std::string_view event) const {
    std::vector<std::string> sources;
    for (const auto& subscriber : subscribers_) {
        if (subscriber.event == event) sources.push_back(subscriber.pluginId);
    }
    return sources;
}

std::string EventBusJson(const EventBus& bus) {
    nlohmann::ordered_json events = nlohmann::ordered_json::array();
    for (const auto& record : bus.Events()) {
        nlohmann::ordered_json fields = nlohmann::ordered_json::array();
        for (const auto& field : record.fields)
            fields.push_back({{"name", field.name}, {"type", std::string(EventFieldTypeName(field.type))}});
        events.push_back({{"id", record.id},
            {"contract", record.contract},
            {"fields", std::move(fields)},
            {"subscribers", bus.Subscribers(record.id)}});
    }
    nlohmann::ordered_json root{{"format", 1}, {"count", bus.Size()}, {"events", std::move(events)}};
    return root.dump(2) + "\n";
}

} // namespace War3Map::Plugins
