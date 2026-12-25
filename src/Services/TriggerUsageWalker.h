#pragma once

#include "War3MapCore/Services/ProjectReferenceIndex.h"
#include "War3MapCore/Text/TextUtil.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace War3Map::Services {

// 触发器语句遍历：参数（含嵌套调用与数组下标）的值与被调用函数归到所在语句。add 每条语句来一次，
// 接着是它的值（连同参数类型：0 预设、1 变量、3 直接写的值）和函数，然后才轮到下一条。
class TriggerUsageWalker {
public:
    TriggerUsageWalker(const Trigger::TriggerDocument& document,
        std::function<std::size_t(Usage)> add, std::function<void(std::size_t, std::string_view, std::int32_t)> value,
        std::function<void(std::size_t, const std::string&)> call)
        : document_(document), add_(std::move(add)), value_(std::move(value)), call_(std::move(call)) {}

    void Walk() {
        for (const auto& trigger : document_.triggers) {
            ownerId_ = TriggerOwnerId(trigger.id);
            owner_ = trigger.name.text;
            for (const std::uint32_t root : trigger.ecas) Statement(root, trigger.enabled == 0, 0);
        }
    }

private:
    static UsagePlace Place(std::int32_t ecaType) {
        switch (ecaType) {
        case 0: return UsagePlace::Event;
        case 1: return UsagePlace::Condition;
        default: return UsagePlace::Action;
        }
    }

    void Statement(std::uint32_t index, bool disabled, std::size_t depth) {
        if (index >= document_.ecaNodes.size() || depth > 256) return;
        const auto& eca = document_.ecaNodes[index];
        const bool off = disabled || eca.enabled == 0;
        Usage usage;
        usage.module = UsageModule::Triggers;
        usage.ownerId = ownerId_;
        usage.owner = owner_;
        usage.place = Place(eca.type);
        usage.ecaIndex = index;
        usage.disabled = off;
        const std::size_t id = add_(std::move(usage));
        call_(id, eca.name.text);
        for (const std::uint32_t argument : eca.arguments) Argument(argument, id, depth + 1);
        for (const std::uint32_t child : eca.children) Statement(child, off, depth + 1);
    }

    void Argument(std::uint32_t index, std::size_t usage, std::size_t depth) {
        if (index >= document_.argumentNodes.size() || depth > 256) return;
        const auto& argument = document_.argumentNodes[index];
        if (argument.callEca && *argument.callEca < document_.ecaNodes.size()) {
            const auto& call = document_.ecaNodes[*argument.callEca];
            call_(usage, call.name.text);
            for (const std::uint32_t nested : call.arguments) Argument(nested, usage, depth + 1);
        } else {
            const std::string_view value = Text::TrimHorizontal(argument.value.text);
            if (!value.empty()) value_(usage, value, argument.type);
        }
        if (argument.indexArgument) Argument(*argument.indexArgument, usage, depth + 1);
    }

    const Trigger::TriggerDocument& document_;
    std::function<std::size_t(Usage)> add_;
    std::function<void(std::size_t, std::string_view, std::int32_t)> value_;
    std::function<void(std::size_t, const std::string&)> call_;
    std::string ownerId_;
    std::string owner_;
};

} // namespace War3Map::Services
