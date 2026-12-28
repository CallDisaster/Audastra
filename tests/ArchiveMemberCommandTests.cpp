#include "ArchiveMemberCommand.h"

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Services/ArchiveExpand.h"

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace War3Map;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* data = reinterpret_cast<const std::byte*>(text.data());
    return {data, data + text.size()};
}

int Run(std::vector<std::wstring> arguments) {
    arguments.insert(arguments.begin(), {L"war3-map-cli", L"archive-member-add"});
    std::vector<wchar_t*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    return Cli::RunArchiveMemberAdd(static_cast<int>(argv.size()), argv.data());
}

int RunRemove(std::vector<std::wstring> arguments) {
    arguments.insert(arguments.begin(), {L"war3-map-cli", L"archive-member-remove"});
    std::vector<wchar_t*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    return Cli::RunArchiveMemberRemove(static_cast<int>(argv.size()), argv.data());
}

std::wstring Wide(const std::string& text) { return {text.begin(), text.end()}; }

} // namespace

int main() {
    try {
        const auto root = std::filesystem::temp_directory_path()
            / ("audastra-archive-member-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        const auto imp = Resources::ImportTable::CreateEmpty().Serialize();
        Require(imp.Succeeded() && imp.value, "empty import table");
        const std::vector<MapArchiveMember> members{{"war3map.j", Bytes("function main takes nothing returns nothing\nendfunction\n")},
            {"war3map.imp", *imp.value}, {"war3mapImported\\old.mdx", Bytes("old")}};
        const auto source = root / "source.w3x";
        const auto written = WriteVerifiedArchive(source, members);
        Require(written.Succeeded() && written.value, "write synthetic source map");
        const auto sha = Wide(written.value->sha256);
        const auto payload = root / "Hero.mdx";
        std::ofstream(payload, std::ios::binary) << "MDLX";

        // 编辑器管理的数据文件和已有成员都不能用这个命令写入。
        Require(Run({source.wstring(), sha, (root / "a.w3x").wstring(), L"war3map.w3u", payload.wstring()}) == 2,
            "managed member is rejected");
        Require(Run({source.wstring(), sha, (root / "b.w3x").wstring(), L"WAR3MAPIMPORTED/OLD.MDX", payload.wstring()}) == 2,
            "existing member is not overwritten");
        Require(Run({source.wstring(), sha, (root / "c.w3x").wstring(), L"a.mdx", payload.wstring(),
            L"A.MDX", payload.wstring()}) == 2, "duplicate member is rejected");
        Require(!std::filesystem::exists(root / "a.w3x") && !std::filesystem::exists(root / "b.w3x")
            && !std::filesystem::exists(root / "c.w3x"), "rejected requests write no candidate");

        const auto candidate = root / "added.w3x";
        Require(Run({source.wstring(), sha, candidate.wstring(), L"war3mapImported/Hero.mdx", payload.wstring()}) == 0,
            "new member is added");
        auto opened = MapArchiveSession::Open(candidate);
        Require(opened.Succeeded() && opened.value, "reopen candidate");
        const auto added = opened.value->ReadMember("war3mapImported\\Hero.mdx");
        Require(added.Succeeded() && added.value && *added.value == Bytes("MDLX"), "member bytes are written");
        Require(opened.value->ReadMember("war3mapImported\\old.mdx").value == std::optional{Bytes("old")},
            "existing member is kept");
        bool listed = false;
        for (const auto& member : opened.value->Members())
            if (member.name == "war3mapImported\\Hero.mdx") listed = true;
        Require(listed, "member keeps the author's spelling");
        const auto table = Resources::ImportTable::Parse(*opened.value->ReadMember("war3map.imp").value);
        Require(table.Succeeded() && table.value && table.value->Entries().size() == 1, "import table records the new file");

        // 删除：只删已有的非编辑器管理成员，同时删掉它的导入记录。
        const auto addedSha = Wide(opened.value->SourceSha256());
        Require(RunRemove({candidate.wstring(), addedSha, (root / "r1.w3x").wstring(), L"war3map.j"}) == 2,
            "managed member cannot be removed");
        Require(RunRemove({candidate.wstring(), addedSha, (root / "r2.w3x").wstring(), L"war3mapImported\\missing.mdx"}) == 2,
            "missing member is rejected");
        Require(RunRemove({candidate.wstring(), addedSha, (root / "r3.w3x").wstring(), L"war3mapImported\\Hero.mdx",
            L"WAR3MAPIMPORTED/HERO.MDX"}) == 2, "duplicate removal is rejected");
        Require(RunRemove({candidate.wstring(), sha, (root / "r4.w3x").wstring(), L"war3mapImported\\Hero.mdx"}) == 2,
            "stale source sha is rejected");
        Require(!std::filesystem::exists(root / "r1.w3x") && !std::filesystem::exists(root / "r2.w3x")
            && !std::filesystem::exists(root / "r3.w3x") && !std::filesystem::exists(root / "r4.w3x"),
            "rejected removals write no candidate");
        const auto removedPath = root / "removed.w3x";
        Require(RunRemove({candidate.wstring(), addedSha, removedPath.wstring(), L"WAR3MAPIMPORTED/HERO.MDX"}) == 0,
            "listed member is removed regardless of spelling");
        auto removed = MapArchiveSession::Open(removedPath);
        Require(removed.Succeeded() && removed.value, "reopen removal candidate");
        Require(!removed.value->HasMember("war3mapImported\\Hero.mdx"), "member is gone");
        Require(removed.value->ReadMember("war3mapImported\\old.mdx").value == std::optional{Bytes("old")},
            "other members are kept");
        const auto afterTable = Resources::ImportTable::Parse(*removed.value->ReadMember("war3map.imp").value);
        Require(afterTable.Succeeded() && afterTable.value && afterTable.value->Entries().empty(), "import record is removed");

        // 中文名照样加进地图、照样展开到磁盘上。é 和 É 在地图里是两个文件，在磁盘上是同一个名字：后来的不盖上去，也说出来。
        const auto widePath = root / "wide.w3x", folder = root / "wide";
        Require(Run({source.wstring(), sha, widePath.wstring(), L"图标/背景.mdx", payload.wstring(),
            L"\u00C9.txt", payload.wstring(), L"\u00E9.txt", payload.wstring()}) == 0, "Chinese names are added");
        auto wide = MapArchiveSession::Open(widePath);
        Require(wide.Succeeded() && wide.value && wide.value->ReadMember("图标\\背景.mdx").value == std::optional{Bytes("MDLX")}, "and read back");
        const auto expanded = Services::ExpandArchive(widePath, wide.value->SourceSha256(), folder);
        Require(expanded.Succeeded() && expanded.value && std::filesystem::is_regular_file(folder / L"图标" / L"背景.mdx")
            && std::filesystem::is_regular_file(folder / L"\u00E9.txt"), "the folder on the disk has the same names");
        Require(std::ranges::count_if(expanded.value->skipped, [](const auto& one) { return one.reason == "case-collision"; }) == 1,
            "the one the disk cannot keep apart is named");

        // 未列入导入清单的成员也能删，清单保持原字节。
        const auto unlistedPath = root / "unlisted.w3x";
        Require(RunRemove({source.wstring(), sha, unlistedPath.wstring(), L"war3mapImported\\old.mdx"}) == 0,
            "unlisted member is removed");
        auto unlisted = MapArchiveSession::Open(unlistedPath);
        Require(unlisted.Succeeded() && unlisted.value && !unlisted.value->HasMember("war3mapImported\\old.mdx"),
            "unlisted member is gone");
        Require(unlisted.value->ReadMember("war3map.imp").value == std::optional{*imp.value}, "import table bytes unchanged");

        // 从没导入过文件的图没有导入清单：删的时候不凭空写一份，加的时候才有。
        const auto bare = WriteVerifiedArchive(root / "bare.w3x", std::vector{members[0], members[2]});
        Require(bare.Succeeded() && bare.value, "write a map without an import table");
        const auto bareSha = Wide(bare.value->sha256);
        const auto barePath = bare.value->path.wstring();
        Require(RunRemove({barePath, bareSha, (root / "bare-removed.w3x").wstring(), L"war3mapImported\\old.mdx"}) == 0
            && !MapArchiveSession::Open(root / "bare-removed.w3x").value->HasMember("war3map.imp"), "nothing to list, no table");
        Require(Run({barePath, bareSha, (root / "bare-added.w3x").wstring(), L"war3mapImported\\Hero.mdx", payload.wstring()}) == 0, "the first file is added");
        const auto first = Resources::ImportTable::Parse(*MapArchiveSession::Open(root / "bare-added.w3x").value->ReadMember("war3map.imp").value);
        Require(first.Succeeded() && first.value && first.value->Entries().size() == 1, "and starts the table");

        // 头像没有人直接写，写着的是它跟着的模型：没确认不删，确认了也写明跟着谁。
        auto named = members;
        named.front().data = Bytes("function main takes nothing returns nothing\n"
            "call AddSpecialEffect(\"war3mapImported\\\\Hero.mdx\", 0, 0)\nendfunction\n");
        named.push_back({"war3mapImported\\Hero_portrait.mdx", Bytes("portrait")});
        const auto portraits = WriteVerifiedArchive(root / "portraits.w3x", named);
        Require(portraits.Succeeded() && portraits.value, "write a map with a portrait");
        const std::vector<std::wstring> portrait{portraits.value->path.wstring(), Wide(portraits.value->sha256),
            (root / "portrait-removed.w3x").wstring(), L"war3mapImported\\Hero_portrait.mdx"};
        Require(RunRemove(portrait) == 2 && !std::filesystem::exists(portrait[2]), "the portrait of a named model is not removed unasked");
        auto confirmed = portrait;
        confirmed.push_back(L"--allow-referenced");
        std::ostringstream shown;
        auto* const console = std::cout.rdbuf(shown.rdbuf());
        const auto portraitRemoved = RunRemove(confirmed);
        std::cout.rdbuf(console);
        Require(portraitRemoved == 0 && shown.str().find("mentioned_in=war3map.j kind=script count=1 "
            "via=war3mapImported\\Hero.mdx removed_member=war3mapImported\\Hero_portrait.mdx\n") != std::string::npos, "the report names the model it follows");
        std::filesystem::remove_all(root);
        std::cout << "archive-member-add tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
