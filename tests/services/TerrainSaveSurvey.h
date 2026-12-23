#pragma once

#include <fstream>
#include <nlohmann/json.hpp>

// 只读普查：一批真实地图各做几种地形修改，只问保存计划放不放行，不写任何文件。
// 列表每行一张图；每张图输出一行 JSON，读不出来的写明原因，不中断后面的。
int SurveyTerrainSaves(const std::filesystem::path& game, const std::filesystem::path& list,
    std::size_t part, std::size_t parts) {
    using namespace War3Map;
    std::ifstream input(list, std::ios::binary);
    Require(input.good() && parts && part < parts, "survey needs a readable list and a valid part");
    std::vector<std::string> paths;
    for (std::string line; std::getline(input, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) paths.push_back(std::move(line));
    }
    for (std::size_t index = part; index < paths.size(); index += parts) {
        nlohmann::json row{{"map", index}};
        try {
            const auto source = Take(MapArchiveSession::Open(IO::PathFromUtf8(paths[index])));
            const auto terrain = Take(ParseMapTerrain(Take(source.ReadMember("war3map.w3e"))));
            const auto& grid = *terrain.Snapshot();
            const auto width = grid.header.width, height = grid.header.height;
            row["size"] = {width, height};
            std::vector<SpecialDoodadPlacement> specials;
            if (source.HasMember("war3map.doo")) specials = Take(ParseDoodadPlacements(Take(source.ReadMember("war3map.doo")))).specialDoodads;
            row["special"] = specials.size();
            const auto document = MapDocument::FromMembers(source.Members());
            for (const auto& member : document.Members())
                if (!member.diagnostics.empty()) row["notes"][member.memberName] = member.diagnostics.front().code + "：" + member.diagnostics.front().message;
            const auto world = [&](std::uint32_t x, std::uint32_t y) {
                return TerrainStrokePoint{double(grid.header.offset[0]) + x * 128.0, double(grid.header.offset[1]) + y * 128.0};
            };
            const auto edit = [&](const char* name, TerrainBrushKind kind, std::uint32_t x, std::uint32_t y) {
                MapDataEditSession session(document);
                Check(session.AttachTerrain(Take(source.ReadMember("war3map.w3e"))));
                if (source.HasMember("war3map.wpm")) Check(session.AttachPathing(Take(source.ReadMember("war3map.wpm"))));
                TerrainBrush brush; brush.kind = kind; brush.radius = 1;
                if (kind == TerrainBrushKind::Texture) {
                    const auto current = grid.vertices[std::size_t{y} * width + x].textureAndFlagsRaw & 15u;
                    const auto& tiles = grid.header.groundTilesets;
                    if (tiles.size() < 2) { row[name] = "one_tile"; return; }
                    brush.groundTexture = tiles[(current + 1) % tiles.size()]; brush.variation = 0;
                } else brush.strength = 32;
                const auto point = world(x, y);
                const auto painted = session.EditTerrain(brush, std::span(&point, 1), false);
                if (!painted.Succeeded()) { row[name] = "edit:" + painted.diagnostics.front().code; return; }
                const auto plan = TerrainPathingSave::PrepareForSave(source, session, game);
                const auto& failure = plan.Succeeded() && plan.value ? plan.value->SaveGate().diagnostics : plan.diagnostics;
                const auto first = std::ranges::find_if(failure, [](const auto& item) { return item.severity == DiagnosticSeverity::Error; });
                row[name] = first == failure.end() ? "ok" : first->code;
                if (first != failure.end() && !row.contains("why")) row["why"] = first->message;
            };
            // 来源里和重建对不上的格子：按“来源值>重建值”计数，并记下每种最先出现的一格。
            const auto rules = TerrainPathingSave::CaptureNative(source, grid, grid, game, kSaveBytes);
            if (rules.Succeeded() && rules.value && source.HasMember("war3map.wpm")) {
                const auto native = rules.value->GenerateNative(grid, kSaveBytes);
                const auto old = Take(source.ReadMember("war3map.wpm"));
                if (native.Succeeded() && native.value && old.size() == native.value->size() + 16) {
                    std::map<std::string, std::pair<std::size_t, std::size_t>> kinds;
                    for (std::size_t i = 0; i < native.value->size(); ++i) {
                        const auto actual = old[i + 16] & std::byte{0xee};
                        if (actual == (*native.value)[i]) continue;
                        auto& kind = kinds.try_emplace(std::to_string(std::to_integer<unsigned>(actual)) + ">"
                            + std::to_string(std::to_integer<unsigned>((*native.value)[i])), 0, i).first->second;
                        ++kind.first;
                    }
                    for (const auto& [name, kind] : kinds)
                        row["differs"][name] = {kind.first, kind.second % ((width - 1) * 4), kind.second / ((width - 1) * 4)};
                }
            }
            edit("texture", TerrainBrushKind::Texture, width / 2, height / 2);
            edit("raise", TerrainBrushKind::Raise, width / 2, height / 2);
            if (!specials.empty()) {
                const auto& at = specials.front().position;
                const auto x = std::uint32_t(std::clamp<std::int64_t>(at[0], 1, width - 2)), y = std::uint32_t(std::clamp<std::int64_t>(at[1], 1, height - 2));
                edit("texture_near", TerrainBrushKind::Texture, x, y);
                edit("raise_near", TerrainBrushKind::Raise, x, y);
            }
        } catch (const std::exception& error) { row["unreadable"] = error.what(); }
        std::cout << row.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << std::endl;
    }
    return 0;
}
