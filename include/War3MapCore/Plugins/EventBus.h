#pragma once
// 事件总线：编辑器里“发生了什么”的统一出口（开图、保存前后、切模块、选中变化……）。
// 每种事件先定义契约（id、契约版本、字段名和类型），发出时字段必须和契约逐个对上，对不上的不发。
// 字段只放稳定 id、路径、修订号这类与语言无关的值，不放指针和控件。
// 订阅记在来源名下（core 或插件 id），停用插件时整体退订。
// 送达顺序固定：core 的订阅在前，其余按插件 id，同一来源按订阅的先后。
// 处理函数里再发事件不会插队：排在当前这一个送完之后。处理函数里可以订阅、退订，对正在送的这一个事件不生效。
// 这一版只有进程内的同步分发；给插件用时的预算（不能挡住界面）以后加在这里。不依赖 Qt。

#include "War3MapCore/Types.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace War3Map::Plugins {

// 字段类型。顺序和 EventValue 的备选一一对应。
enum class EventFieldType : std::uint8_t { String, Integer, Boolean, StringList };

[[nodiscard]] std::string_view EventFieldTypeName(EventFieldType type);

using EventValue = std::variant<std::string, std::int64_t, bool, std::vector<std::string>>;

struct EventFieldRecord {
    std::string name;
    EventFieldType type = EventFieldType::String;
};

struct EventRecord {
    std::string id;        // 按含义起名：map.opened、selection.changed
    std::string contract;  // 契约版本，三段写满
    std::vector<EventFieldRecord> fields;
};

struct EventField {
    std::string name;
    EventValue value;

    // 明确写出类型，免得字面量被当成别的备选。
    [[nodiscard]] static EventField Text(std::string name, std::string value);
    [[nodiscard]] static EventField Number(std::string name, std::int64_t value);
    [[nodiscard]] static EventField Flag(std::string name, bool value);
    [[nodiscard]] static EventField List(std::string name, std::vector<std::string> values);
};

struct Event {
    std::string id;
    // 和契约里的字段同序。
    std::vector<EventField> fields;
    // 发出的先后，从 1 起。
    std::uint64_t sequence = 0;

    [[nodiscard]] const EventValue* Find(std::string_view name) const;
    // 取某个类型的字段；没有这个字段或类型不对时返回空值（空串、0、false、空表）。
    [[nodiscard]] std::string Text(std::string_view name) const;
    [[nodiscard]] std::int64_t Number(std::string_view name) const;
    [[nodiscard]] bool Flag(std::string_view name) const;
    [[nodiscard]] std::vector<std::string> List(std::string_view name) const;
};

class EventBus {
public:
    using Handler = std::function<void(const Event& event)>;
    using Subscription = std::uint64_t;

    EventBus() = default;
    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // 定义一种事件。id 写法同插槽（点分段、小写开头），重复定义、契约版本不是三段、字段名不合规或重名都拒绝。
    [[nodiscard]] Status Define(EventRecord record);
    // 订阅。事件没定义、没给处理函数、没写来源都拒绝。subscription 不为空时写回订阅号，退订用。
    [[nodiscard]] Status Subscribe(std::string_view event, std::string pluginId, Handler handler, Subscription* subscription = nullptr);
    void Unsubscribe(Subscription subscription);
    // 停用插件时整体退订。
    void RemovePlugin(std::string_view pluginId);

    // 发出事件。字段必须和契约同名、同序、同类型。处理函数里调用时只排队，由最外层那次调用依次送完。
    [[nodiscard]] Status Publish(std::string_view event, std::vector<EventField> fields = {});

    [[nodiscard]] const EventRecord* Find(std::string_view event) const;
    // 全部事件，按 id 排序。
    [[nodiscard]] std::span<const EventRecord> Events() const noexcept { return events_; }
    [[nodiscard]] std::size_t Size() const noexcept { return events_.size(); }
    // 一种事件的订阅来源，按送达顺序（同一来源订阅几次列几次）。
    [[nodiscard]] std::vector<std::string> Subscribers(std::string_view event) const;
    // 已经发出过多少个事件。
    [[nodiscard]] std::uint64_t Published() const noexcept { return sequence_; }

private:
    struct Subscriber {
        Subscription id = 0;
        std::string pluginId;
        std::string event;
        Handler handler;
    };

    [[nodiscard]] bool IsSubscribed(Subscription subscription) const;

    std::vector<EventRecord> events_;
    std::vector<Subscriber> subscribers_; // 按送达顺序排好
    std::deque<Event> pending_;
    bool dispatching_ = false;
    std::uint64_t sequence_ = 0;
    Subscription nextSubscription_ = 1;
};

// 只读导出（--dump-events）：{"format":1,"count":N,"events":[{id,contract,fields:[{name,type}],subscribers:[来源…]}]}，按 id 排序。
[[nodiscard]] std::string EventBusJson(const EventBus& bus);

} // namespace War3Map::Plugins
