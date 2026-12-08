#include "War3MapCore/Plugins/CoreEvents.h"

#include <initializer_list>
#include <string>
#include <utility>

namespace War3Map::Plugins {

Status DefineCoreEvents(EventBus& bus) {
    using Type = EventFieldType;
    const auto define = [&bus](std::string_view id, std::initializer_list<EventFieldRecord> fields) {
        EventRecord record;
        record.id = std::string(id);
        record.contract = "1.0.0";
        record.fields = fields;
        return bus.Define(std::move(record));
    };

    // path：打开的地图文件，或目录形式地图的目录。generation：编辑基线的代数，每开一次图加一。
    if (auto status = define(EventId::kMapOpened, {{"path", Type::String}, {"kind", Type::String}, {"generation", Type::Integer}});
        !status.Succeeded()) return status;
    if (auto status = define(EventId::kMapClosed, {{"path", Type::String}}); !status.Succeeded()) return status;

    // target：要写到的地图文件。kind：save（写回当前地图）、saveAs（另存并改用新文件）、test（测试副本，不改当前地图）。
    if (auto status = define(EventId::kMapSaving, {{"target", Type::String}, {"kind", Type::String}}); !status.Succeeded()) return status;
    if (auto status = define(EventId::kMapSaved, {{"target", Type::String}, {"kind", Type::String}, {"ok", Type::Boolean}});
        !status.Succeeded()) return status;

    if (auto status = define(EventId::kModuleChanged, {{"module", Type::String}}); !status.Succeeded()) return status;

    // stack：triggers、objects、mapData、mapSettings、sounds、assets。text：那条命令在撤销菜单里显示的名字。
    if (auto status = define(EventId::kHistoryChanged, {{"stack", Type::String}, {"action", Type::String}, {"text", Type::String}});
        !status.Succeeded()) return status;

    // run：这一局的编号。map：测试副本的路径。interactive：作者自己点的测试为真，助手的后台测试为假。
    if (auto status = define(EventId::kTestStarted, {{"run", Type::String}, {"map", Type::String}, {"interactive", Type::Boolean}});
        !status.Succeeded()) return status;
    if (auto status = define(EventId::kTestFinished, {{"run", Type::String}}); !status.Succeeded()) return status;

    if (auto status = define(EventId::kThemeChanged, {{"theme", Type::String}}); !status.Succeeded()) return status;
    return Status::Ok();
}

} // namespace War3Map::Plugins
