#include "War3MapCore/Trigger/TriggerNodeReplacement.h"

#include "TriggerIdAllocation.h"
#include "TriggerNodeStorage.h"

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <utility>

namespace War3Map::Trigger {
namespace detail {

void MarkSubtreeNodes(
    const TriggerDocument& document,
    std::span<const std::uint32_t> roots,
    std::vector<char>& removedEca,
    std::vector<char>& removedArg,
    std::span<const std::uint32_t> argumentRoots) {
    std::vector<std::uint32_t> pendingEcas(roots.begin(), roots.end());
    std::vector<std::uint32_t> pendingArgs(argumentRoots.begin(), argumentRoots.end());
    while (!pendingEcas.empty() || !pendingArgs.empty()) {
        while (!pendingEcas.empty()) {
            const std::uint32_t index = pendingEcas.back();
            pendingEcas.pop_back();
            if (index >= document.ecaNodes.size() || removedEca[index]) {
                continue;
            }
            removedEca[index] = 1;
            const EcaNode& node = document.ecaNodes[index];
            pendingEcas.insert(
                pendingEcas.end(), node.children.begin(), node.children.end());
            pendingArgs.insert(
                pendingArgs.end(), node.arguments.begin(), node.arguments.end());
        }
        while (!pendingArgs.empty()) {
            const std::uint32_t index = pendingArgs.back();
            pendingArgs.pop_back();
            if (index >= document.argumentNodes.size() || removedArg[index]) {
                continue;
            }
            removedArg[index] = 1;
            const ArgumentNode& argument = document.argumentNodes[index];
            if (argument.callEca.has_value()) {
                pendingEcas.push_back(*argument.callEca);
            }
            if (argument.indexArgument.has_value()) {
                pendingArgs.push_back(*argument.indexArgument);
            }
        }
    }
}

void CompactNodes(
    TriggerDocument& document,
    const std::vector<char>& removedEca,
    const std::vector<char>& removedArg) {
    std::vector<std::uint32_t> ecaRemap(document.ecaNodes.size(), kInvalidNodeIndex);
    std::size_t keptEcas = 0;
    for (std::size_t i = 0; i < document.ecaNodes.size(); ++i) {
        if (removedEca[i]) {
            continue;
        }
        ecaRemap[i] = static_cast<std::uint32_t>(keptEcas);
        if (keptEcas != i) document.ecaNodes[keptEcas] = std::move(document.ecaNodes[i]);
        ++keptEcas;
    }
    document.ecaNodes.erase(document.ecaNodes.begin() + static_cast<std::ptrdiff_t>(keptEcas), document.ecaNodes.end());
    std::vector<std::uint32_t> argRemap(document.argumentNodes.size(), kInvalidNodeIndex);
    std::size_t keptArgs = 0;
    for (std::size_t i = 0; i < document.argumentNodes.size(); ++i) {
        if (removedArg[i]) {
            continue;
        }
        argRemap[i] = static_cast<std::uint32_t>(keptArgs);
        if (keptArgs != i) document.argumentNodes[keptArgs] = std::move(document.argumentNodes[i]);
        ++keptArgs;
    }
    document.argumentNodes.erase(
        document.argumentNodes.begin() + static_cast<std::ptrdiff_t>(keptArgs), document.argumentNodes.end());
    const auto remapList = [](
        std::vector<std::uint32_t>& list,
        const std::vector<std::uint32_t>& remap) {
        auto out = list.begin();
        for (const std::uint32_t slot : list) {
            if (slot < remap.size() && remap[slot] != kInvalidNodeIndex) {
                *out++ = remap[slot];
            }
            // 指向已删除子树的槽位（仅摘除点）由调用方先行摘除；其余视为损坏丢弃。
        }
        list.erase(out, list.end());
    };
    for (auto& node : document.ecaNodes) {
        remapList(node.children, ecaRemap);
        remapList(node.arguments, argRemap);
    }
    for (auto& argument : document.argumentNodes) {
        if (argument.callEca.has_value()) {
            const std::uint32_t slot = *argument.callEca;
            argument.callEca =
                (slot < ecaRemap.size() && ecaRemap[slot] != kInvalidNodeIndex)
                ? std::optional<std::uint32_t>(ecaRemap[slot])
                : std::nullopt;
        }
        if (argument.indexArgument.has_value()) {
            const std::uint32_t slot = *argument.indexArgument;
            argument.indexArgument =
                (slot < argRemap.size() && argRemap[slot] != kInvalidNodeIndex)
                ? std::optional<std::uint32_t>(argRemap[slot])
                : std::nullopt;
        }
    }
    for (auto& trigger : document.triggers) {
        remapList(trigger.ecas, ecaRemap);
    }
}

} // namespace detail

namespace {
// 一类节点（条件动作或参数）的空位分配：同编号的回到原位，其余先填空位再追加。
template <class Node>
struct Slots {
    std::vector<Node>& nodes;
    std::vector<char> freed;
    std::unordered_map<StableId, std::uint32_t> byId;
    std::vector<std::uint32_t> spare;

    void Index() {
        for (std::uint32_t i = 0; i < freed.size(); ++i)
            if (freed[i]) byId.emplace(nodes[i].id, i);
    }
    [[nodiscard]] std::vector<std::uint32_t> Claim(const std::vector<Node>& incoming) {
        std::vector<std::uint32_t> at(incoming.size(), kInvalidNodeIndex);
        for (std::size_t i = 0; i < incoming.size(); ++i) {
            const auto found = byId.find(incoming[i].id);
            if (found == byId.end()) continue;
            at[i] = found->second;
            freed[found->second] = 0;
            byId.erase(found);
        }
        return at;
    }
    void CollectSpare() {
        for (std::uint32_t i = static_cast<std::uint32_t>(freed.size()); i-- > 0;)
            if (freed[i]) spare.push_back(i);
    }
    void Place(std::vector<std::uint32_t>& at) {
        for (auto& index : at) {
            if (index != kInvalidNodeIndex) continue;
            if (!spare.empty()) {
                index = spare.back();
                spare.pop_back();
                freed[index] = 0;
                nodes[index].origin = {};
            } else {
                index = static_cast<std::uint32_t>(nodes.size());
                nodes.emplace_back();
            }
        }
    }
    void Write(std::uint32_t index, Node&& node) {
        node.origin = std::move(nodes[index].origin);
        nodes[index] = std::move(node);
    }
};
} // namespace

void ReplaceTriggerNodes(TriggerDocument& document, std::vector<TriggerNodes> replacements) {
    std::unordered_map<StableId, TriggerRecord*> owners;
    owners.reserve(replacements.size());
    for (const auto& item : replacements) owners.emplace(item.triggerId, nullptr);
    for (auto& trigger : document.triggers)
        if (const auto found = owners.find(trigger.id); found != owners.end()) found->second = &trigger;
    std::erase_if(replacements, [&](const TriggerNodes& item) { return !owners.at(item.triggerId); });

    Slots<EcaNode> ecas{document.ecaNodes, std::vector<char>(document.ecaNodes.size()), {}, {}};
    Slots<ArgumentNode> arguments{document.argumentNodes, std::vector<char>(document.argumentNodes.size()), {}, {}};
    for (const auto& item : replacements)
        detail::MarkSubtreeNodes(document, owners.at(item.triggerId)->ecas, ecas.freed, arguments.freed);
    ecas.Index();
    arguments.Index();
    // 先让全部同编号节点回到原位，再分配空位，免得别的触发器的新节点占了它们的位置。
    std::vector<std::vector<std::uint32_t>> ecaAt, argumentAt;
    for (const auto& item : replacements) {
        ecaAt.push_back(ecas.Claim(item.ecas));
        argumentAt.push_back(arguments.Claim(item.arguments));
    }
    ecas.CollectSpare();
    arguments.CollectSpare();
    for (std::size_t i = 0; i < replacements.size(); ++i) {
        auto& item = replacements[i];
        ecas.Place(ecaAt[i]);
        arguments.Place(argumentAt[i]);
        for (std::size_t k = 0; k < item.ecas.size(); ++k) {
            auto& node = item.ecas[k];
            for (auto& child : node.children) child = ecaAt[i][child];
            for (auto& argument : node.arguments) argument = argumentAt[i][argument];
            ecas.Write(ecaAt[i][k], std::move(node));
        }
        for (std::size_t k = 0; k < item.arguments.size(); ++k) {
            auto& argument = item.arguments[k];
            if (argument.callEca) argument.callEca = ecaAt[i][*argument.callEca];
            if (argument.indexArgument) argument.indexArgument = argumentAt[i][*argument.indexArgument];
            arguments.Write(argumentAt[i][k], std::move(argument));
        }
        for (auto& root : item.roots) root = ecaAt[i][root];
        owners.at(item.triggerId)->ecas = std::move(item.roots);
    }
    if (ecas.spare.empty() && arguments.spare.empty()) return;
    // 追加过的节点不在标记数组里，补成“保留”。
    ecas.freed.resize(document.ecaNodes.size(), 0);
    arguments.freed.resize(document.argumentNodes.size(), 0);
    detail::CompactNodes(document, ecas.freed, arguments.freed);
}

std::uint64_t ReserveGeneratedIds(TriggerDocument& document) {
    return document.idFloor = detail::NextGeneratedCounter(document) - 1;
}

bool PlausibleId(StableId id) noexcept {
    return id && ((id & ~detail::kGeneratedMask) != detail::kGeneratedDomain || (id & detail::kSeatCounterMask) <= detail::kSeatCounterMask / 2);
}

} // namespace War3Map::Trigger
