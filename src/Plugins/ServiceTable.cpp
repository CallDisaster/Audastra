#include "War3MapCore/Plugins/ServiceTable.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>

namespace War3Map::Plugins {

bool IsValidContractVersion(std::string_view text) {
    int parts = 0;
    std::size_t at = 0;
    while (at <= text.size()) {
        const std::size_t dot = std::min(text.find('.', at), text.size());
        const std::string_view part = text.substr(at, dot - at);
        if (part.empty() || part.size() > 9) return false;
        if (part.size() > 1 && part.front() == '0') return false;
        if (!std::all_of(part.begin(), part.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) return false;
        ++parts;
        at = dot + 1;
    }
    return parts == 3;
}

std::string_view ServiceReplaceName(ServiceReplace replace) {
    switch (replace) {
    case ServiceReplace::No: return "no";
    case ServiceReplace::RestrictedLua: return "restricted_lua";
    case ServiceReplace::Unsafe: return "unsafe";
    case ServiceReplace::Native: return "native";
    }
    return "no";
}

bool IsValidServiceId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    bool segmentStart = true;
    int segments = 0;
    for (const char ch : id) {
        if (ch == '.') {
            if (segmentStart) return false; // 空段
            segmentStart = true;
            continue;
        }
        const bool lower = ch >= 'a' && ch <= 'z';
        const bool upper = ch >= 'A' && ch <= 'Z';
        const bool digit = ch >= '0' && ch <= '9';
        if (segmentStart) {
            if (!lower) return false;
            segmentStart = false;
            ++segments;
        } else if (!lower && !upper && !digit) {
            return false;
        }
    }
    return !segmentStart && segments >= 2;
}

std::span<const std::string_view> KernelReservedNamespaces() {
    // 整个名字空间都留给内核的。
    static constexpr std::string_view kNamespaces[] = {"kernel", "plugins", "safeMode", "crash", "reliability", "update",
        "signature", "errorReport"};
    return kNamespaces;
}

std::span<const std::string_view> KernelReservedItems() {
    // 别的名字空间里留给内核的那几项（连同它们下面的子项）。
    static constexpr std::string_view kItems[] = {"save.backup", "save.verify", "save.commit", "settings.protected",
        "shell.plugins"};
    return kItems;
}

bool IsKernelReservedServiceId(std::string_view id) {
    const std::string_view first = id.substr(0, id.find('.'));
    for (const std::string_view reserved : KernelReservedNamespaces())
        if (first == reserved) return true;
    for (const std::string_view reserved : KernelReservedItems())
        if (id == reserved || (id.size() > reserved.size() && id.starts_with(reserved) && id[reserved.size()] == '.')) return true;
    return false;
}

const ServiceTable::Entry* ServiceTable::Find(std::string_view id) const {
    const auto found = std::lower_bound(entries_.begin(), entries_.end(), id,
        [](const Entry& entry, std::string_view key) { return entry.record.id < key; });
    return found != entries_.end() && found->record.id == id ? &*found : nullptr;
}

Status ServiceTable::Add(ServiceRecord record, std::type_index type, void* instance) {
    if (!IsValidServiceId(record.id))
        return Status::Failure("Plugins", "SERVICE_ID_INVALID", "服务 id“" + record.id + "”的写法不对。");
    if (IsKernelReservedServiceId(record.id))
        return Status::Failure("Plugins", "SERVICE_ID_RESERVED", "“" + record.id + "”留在内核里，不能登记进服务表。");
    if (!IsValidContractVersion(record.contract))
        return Status::Failure("Plugins", "SERVICE_CONTRACT_INVALID",
            "服务“" + record.id + "”的契约版本“" + record.contract + "”要写成三段数字。");
    if (record.provider.empty())
        return Status::Failure("Plugins", "SERVICE_PROVIDER_MISSING", "服务“" + record.id + "”没有写提供者。");
    if (Find(record.id))
        return Status::Failure("Plugins", "SERVICE_DUPLICATE", "服务“" + record.id + "”重复登记。");
    const auto position = std::lower_bound(entries_.begin(), entries_.end(), record.id,
        [](const Entry& entry, const std::string& key) { return entry.record.id < key; });
    entries_.insert(position, Entry{std::move(record), type, instance});
    return Status::Ok();
}

std::string ServiceTableJson(const ServiceTable& table) {
    nlohmann::ordered_json services = nlohmann::ordered_json::array();
    for (const auto& entry : table.Entries()) {
        services.push_back({{"id", entry.record.id},
            {"contract", entry.record.contract},
            {"provider", entry.record.provider},
            {"implementation", entry.record.implementation},
            {"replace", std::string(ServiceReplaceName(entry.record.replace))},
            {"hookable", entry.record.hookable},
            {"bound", entry.instance != nullptr}});
    }
    nlohmann::ordered_json root{{"format", 1}, {"count", table.Size()}, {"services", std::move(services)}};
    return root.dump(2) + "\n";
}

} // namespace War3Map::Plugins
