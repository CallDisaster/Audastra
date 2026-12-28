#include "War3MapCore/Services/ImportListSave.h"

#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Services/MapSaveService.h"

#include <map>
#include <set>

namespace War3Map::Services {

void AdoptImportNames(MapSaveTask& task) {
    constexpr std::string_view list = "war3map.imp";
    if (!task.archive) return;
    const auto key = [](std::string_view name) { return Resources::CanonicalImportPath(name).value.value_or(""); };
    std::map<std::string, const std::vector<std::byte>*> written;
    for (const auto& item : task.replacements) written[key(item.name)] = &item.data;
    std::set<std::string> removed;
    for (const auto& name : task.removals) removed.insert(key(name));
    const auto present = [&](std::string_view name) { // 存好以后图里有没有
        const auto path = key(name);
        return written.contains(path) || (!removed.contains(path) && task.archive->HasMember(name));
    };
    if (!present(list)) return;
    const auto edited = written.find(key(list));
    const auto source = edited == written.end() ? task.archive->ReadMember(list) : Result<std::vector<std::byte>>::Success(*edited->second);
    if (!source.value) return;
    if (auto adopted = Resources::AdoptMemberNames(*source.value, present)) task.ReplaceMember(std::string(list), std::move(*adopted));
}

} // namespace War3Map::Services
