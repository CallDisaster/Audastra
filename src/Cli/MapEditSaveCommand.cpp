#include "MapEditSaveCommand.h"
#include "../Services/SaveProgressStage.h"
#include "War3MapCore/Jass/ScriptTextSource.h"
#include "War3MapCore/IO/FileBytes.h"

#include "War3MapCore/MapData/MapFields.h"
#include "War3MapCore/MapData/TerrainHeightfield.h"
#include "War3MapCore/MapData/PlacementManifest.h"
#include "War3MapCore/Services/MapEditSaveService.h"
#include "War3MapCore/Services/MapScriptTargetSelection.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/ApplicationPaths.h"
#include "War3MapCore/ScriptLimits.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <mutex>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace War3Map;

std::string Utf8Argument(std::wstring_view text) {
    const auto converted = std::filesystem::path(text).u8string();
    return {converted.begin(), converted.end()};
}

void PrintDiagnostics(const std::vector<Diagnostic>& diagnostics) {
    for (const auto& diagnostic : diagnostics) {
        std::cerr << diagnostic.subsystem << ": " << diagnostic.code << ": " << diagnostic.message << '\n';
        if (diagnostic.origin && !diagnostic.origin->source.empty()) {
            const auto path = diagnostic.origin->source.u8string();
            std::cerr << "  " << std::string(path.begin(), path.end()) << ":" << diagnostic.origin->offset << '\n';
        }
    }
}

template<class Number>
std::optional<Number> ParseNumber(std::wstring_view argument) {
    const auto text = Utf8Argument(argument);
    Number value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

int Invalid(std::string_view detail) {
    std::cerr << "MapEdit.Save: SAVE_ARGUMENT_INVALID: " << detail << '\n';
    return 2;
}

// 相对路径在命令入口按当前目录转成绝对路径，后续各保存阶段都用同一基准。
std::filesystem::path AbsolutePathArgument(const wchar_t* text) {
    std::filesystem::path path{std::wstring(text)};
    if (path.empty()) return path;
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    return error ? path : absolute.lexically_normal();
}

std::optional<std::string> ReadUtf8Text(const std::filesystem::path& path, std::string& error) {
    if (Jass::IsAiScriptTextSource(path)) {
        error = std::string(Jass::kAiScriptTextCode) + ": " + std::string(Jass::kAiScriptTextMessage);
        return std::nullopt;
    }
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) { error = "cannot read UTF-8 text file"; return std::nullopt; }
    const auto length = input.tellg();
    if (length < 0 || static_cast<std::uintmax_t>(length) > kScriptBytes) { error = "text file exceeds 128 MiB"; return std::nullopt; }
    std::string text(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    if (!text.empty()) input.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!input || text.find('\0') != std::string::npos) { error = "text file is incomplete or contains NUL"; return std::nullopt; }
    if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
    const auto valid = Trigger::RawText{text, Trigger::TextEncoding::Utf8, {}}.ToBytes();
    if (!valid.Succeeded()) { error = "text file must contain valid UTF-8"; return std::nullopt; }
    return text;
}

// first 指向 trigger ID；完整 roots CSV 为 '-' 时表示明确的空根列表。
std::optional<Trigger::TriggerEditTriggerTarget> ParseGuiTarget(wchar_t** argv, int first, std::string& error) {
    const auto trigger = ParseNumber<std::uint64_t>(argv[first]);
    if (!trigger || !*trigger) { error = "GUI target requires nonzero trigger ID"; return std::nullopt; }
    Trigger::TriggerEditTriggerTarget target{*trigger, {}, Utf8Argument(argv[first + 2])};
    const std::wstring_view csv(argv[first + 1]);
    if (csv != L"-") {
        std::size_t begin = 0;
        do {
            const auto end = csv.find(L',', begin);
            const auto id = ParseNumber<std::uint64_t>(csv.substr(begin, end == csv.npos ? csv.size() - begin : end - begin));
            if (!id || !*id || target.expectedRootIds.size() >= 4096) { error = "GUI roots need at most 4096 nonzero IDs"; return std::nullopt; }
            target.expectedRootIds.push_back(*id);
            if (end == csv.npos) break;
            begin = end + 1;
        } while (true);
    }
    return target;
}

std::optional<Trigger::TriggerTextExpectation> ParseTextExpectation(wchar_t** argv, int first, std::string& error) {
    const auto encoding = Trigger::ParseTriggerEditEncoding(Utf8Argument(argv[first]));
    if (!encoding) { error = "text expectation needs original utf8/utf8-bom/gb18030/latin1 encoding"; return std::nullopt; }
    return Trigger::TriggerTextExpectation{*encoding, Utf8Argument(argv[first + 1]), Utf8Argument(argv[first + 2])};
}

// --field <kind> <row> <row-key> <member-sha256> <field-id> <expected-raw> <new-value>
std::optional<Services::MapEditFieldOperation> ParseField(wchar_t** argv, int index, std::string& error) {
    const auto kind = MapData::ParseMapDataKindId(Utf8Argument(argv[index + 1]));
    const auto row = ParseNumber<std::uint64_t>(argv[index + 2]);
    const auto* field = kind ? MapData::FindMapField(*kind, Utf8Argument(argv[index + 5])) : nullptr;
    if (!kind || !row || !field) {
        error = "--field needs a known kind, a row index, and a field id from map-field-catalog";
        return std::nullopt;
    }
    auto expected = MapData::ParseMapFieldRaw(field->type, Utf8Argument(argv[index + 6]));
    auto value = MapData::ParseMapFieldInput(*field, Utf8Argument(argv[index + 7]));
    if (!expected.Succeeded() || !expected.value || !value.Succeeded() || !value.value) {
        PrintDiagnostics(expected.diagnostics);
        PrintDiagnostics(value.diagnostics);
        error = "--field expected value must use the exact raw form and the new value must match the field type";
        return std::nullopt;
    }
    Services::MapEditFieldOperation operation;
    operation.expectedMemberSha256 = Utf8Argument(argv[index + 4]);
    operation.edit.kind = *kind;
    operation.edit.row = static_cast<std::size_t>(*row);
    operation.edit.expectedRowKey = Utf8Argument(argv[index + 3]);
    operation.edit.field = std::string(field->id);
    operation.edit.expected = std::move(*expected.value);
    operation.edit.value = std::move(*value.value);
    return operation;
}

std::optional<Services::MapEditPlacementSource> ParsePlacementSource(wchar_t** argv, int index,
    std::string& error) {
    const std::wstring_view file(argv[index]);
    const auto row = ParseNumber<std::uint64_t>(argv[index + 1]);
    if ((file != L"units" && file != L"doodads") || !row || *row > UINT32_MAX) {
        error = "placement source needs units or doodads and an unsigned row index";
        return std::nullopt;
    }
    return Services::MapEditPlacementSource{
        file == L"units" ? MapData::PlacementFile::Units : MapData::PlacementFile::Doodads,
        static_cast<std::uint32_t>(*row), Utf8Argument(argv[index + 2]), Utf8Argument(argv[index + 3])};
}

std::optional<Trigger::TriggerEditEcaTarget> ParseTriggerEcaTarget(wchar_t** argv, int index, std::string& error) {
    const auto trigger = ParseNumber<StableId>(argv[index + 1]), eca = ParseNumber<StableId>(argv[index + 2]);
    const auto parent = ParseNumber<StableId>(argv[index + 3]);
    const auto kind = ParseNumber<std::int32_t>(argv[index + 4]), enabled = ParseNumber<std::int32_t>(argv[index + 6]);
    const auto arguments = ParseNumber<std::uint32_t>(argv[index + 8]), children = ParseNumber<std::uint32_t>(argv[index + 9]);
    if (!trigger || !eca || !parent || !kind || !enabled || !arguments || !children) {
        error = "trigger edit requires strict IDs, kind, enabled, argument/child counts"; return std::nullopt;
    }
    Trigger::TriggerEditEcaTarget target{*trigger, *eca, *parent, *kind, Utf8Argument(argv[index + 5]),
        *enabled, {}, *arguments, *children, Utf8Argument(argv[index + 10])};
    if (std::wstring_view(argv[index + 7]) != L"root") {
        const auto child = ParseNumber<std::int32_t>(argv[index + 7]);
        if (!child) { error = "child id must be an int32 or root"; return std::nullopt; }
        target.expectedChildId = *child;
    }
    return target;
}

// --remove-water <circle|square> <vertex-x> <vertex-y> <radius-0..16>
std::optional<Services::MapEditTerrainStroke> ParseRemoveWater(wchar_t** argv, int index, std::string& error) {
    const std::wstring_view shape(argv[index + 1]);
    const auto x = ParseNumber<std::uint32_t>(argv[index + 2]), y = ParseNumber<std::uint32_t>(argv[index + 3]),
        radius = ParseNumber<std::uint32_t>(argv[index + 4]);
    if ((shape != L"circle" && shape != L"square") || !x || !y || !radius || *radius > 16) {
        error = "--remove-water requires circle/square, uint32 vertex indices, and radius 0..16";
        return std::nullopt;
    }
    Services::MapEditTerrainStroke stroke;
    stroke.brush.kind = MapData::TerrainBrushKind::RemoveWater;
    stroke.brush.shape = shape == L"square" ? MapData::TerrainBrushShape::Square : MapData::TerrainBrushShape::Circle;
    stroke.brush.radius = *radius;
    stroke.pointSpace = Services::MapEditPointSpace::TerrainVertex;
    stroke.points.push_back({static_cast<double>(*x), static_cast<double>(*y)});
    return stroke;
}

// --stroke <kind> <circle|square> <vertex-x> <vertex-y> <radius-0..16> <value>
std::optional<Services::MapEditTerrainStroke> ParseStroke(wchar_t** argv, int index, std::string& error) {
    const auto x = ParseNumber<std::uint64_t>(argv[index + 3]);
    const auto y = ParseNumber<std::uint64_t>(argv[index + 4]);
    const auto radius = ParseNumber<std::uint64_t>(argv[index + 5]);
    if (!x || !y || *x > UINT32_MAX || *y > UINT32_MAX || !radius || *radius > 16) {
        error = "stroke x/y must be unsigned vertex indices and radius must be 0..16";
        return std::nullopt;
    }
    Services::MapEditTerrainStroke stroke;
    stroke.pointSpace = Services::MapEditPointSpace::TerrainVertex;
    stroke.points.push_back({static_cast<double>(*x), static_cast<double>(*y)});
    stroke.brush.radius = static_cast<std::uint32_t>(*radius);
    const std::wstring_view kind(argv[index + 1]), shape(argv[index + 2]);
    if (shape == L"circle") stroke.brush.shape = MapData::TerrainBrushShape::Circle;
    else if (shape == L"square") stroke.brush.shape = MapData::TerrainBrushShape::Square;
    else {
        error = "stroke shape must be circle or square";
        return std::nullopt;
    }
    if (kind == L"texture") {
        stroke.brush.kind = MapData::TerrainBrushKind::Texture;
        stroke.brush.groundTexture = Utf8Argument(argv[index + 6]);
        if (stroke.brush.groundTexture.size() != 4 || !std::all_of(stroke.brush.groundTexture.begin(),
            stroke.brush.groundTexture.end(), [](unsigned char c) { return c >= 33 && c <= 126; })) {
            error = "texture value must be a four-byte ASCII rawcode"; return std::nullopt;
        }
        return stroke;
    }
    if (kind == L"water-height" || kind == L"water_height") {
        const auto height = ParseNumber<float>(argv[index + 6]);
        if (!height || !std::isfinite(*height) || *height < -2048 || *height > 2047.75f) {
            error = "water height must be finite and within -2048..2047.75"; return std::nullopt;
        }
        stroke.brush.kind = MapData::TerrainBrushKind::WaterHeight; stroke.brush.waterHeight = *height;
        return stroke;
    }
    if (kind == L"boundary") {
        const std::wstring_view value(argv[index + 6]);
        if (value != L"true" && value != L"false") {
            error = "boundary value must be true or false"; return std::nullopt;
        }
        stroke.brush.kind = MapData::TerrainBrushKind::Boundary;
        stroke.brush.value = value == L"true";
        return stroke;
    }
    if (kind == L"ramp") {
        const std::wstring_view value(argv[index + 6]);
        if (shape != L"circle" || *radius != 0 || (value != L"true" && value != L"false")) {
            error = "ramp requires circle, radius 0 and a true or false value; its three-point dry step is checked by the shared planner";
            return std::nullopt;
        }
        stroke.brush.kind = MapData::TerrainBrushKind::Ramp;
        stroke.brush.value = value == L"true";
        return stroke;
    }
    if (kind != L"raise" && kind != L"lower" && kind != L"smooth") {
        error = "stroke kind must be raise, lower, smooth, texture, water-height, ramp, or boundary";
        return std::nullopt;
    }
    const auto strength = ParseNumber<float>(argv[index + 6]);
    const auto maximum = kind == L"smooth" ? 1.0f : 1024.0f;
    if (!strength || !std::isfinite(*strength) || *strength <= 0 || *strength > maximum) {
        error = "raise/lower strength must be >0..1024 and smooth strength >0..1";
        return std::nullopt;
    }
    using MapData::TerrainBrushKind;
    stroke.brush.kind = kind == L"raise" ? TerrainBrushKind::Raise
        : kind == L"lower" ? TerrainBrushKind::Lower : TerrainBrushKind::Smooth;
    stroke.brush.strength = *strength;
    return stroke;
}

// 通行笔刷按32单位WPM格取落点；尺寸1..8与界面/实时工具保持同一足迹。
std::optional<Services::MapEditTerrainStroke> ParsePathingStroke(
    wchar_t** argv, int index, std::string& error) {
    const std::wstring_view blockedType(argv[index + 1]), shape(argv[index + 2]);
    const auto x = ParseNumber<double>(argv[index + 3]);
    const auto y = ParseNumber<double>(argv[index + 4]);
    const auto size = ParseNumber<std::uint32_t>(argv[index + 5]);
    const std::wstring_view value(argv[index + 6]);
    constexpr double maximumCoordinate = 16777216;
    if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)
        || std::abs(*x) > maximumCoordinate || std::abs(*y) > maximumCoordinate
        || !size || *size < 1 || *size > 8
        || (value != L"true" && value != L"false")) {
        error = "--pathing-stroke requires finite world x/y within +/-16777216, size 1..8, and true or false";
        return std::nullopt;
    }
    Services::MapEditTerrainStroke stroke;
    stroke.pointSpace = Services::MapEditPointSpace::World;
    stroke.brush.kind = MapData::TerrainBrushKind::PathingRestriction;
    if (blockedType == L"walk") stroke.brush.pathingRestrictions = 0x02;
    else if (blockedType == L"fly") stroke.brush.pathingRestrictions = 0x04;
    else if (blockedType == L"build") stroke.brush.pathingRestrictions = 0x08;
    else { error = "--pathing-stroke blocked type must be walk, fly, or build"; return std::nullopt; }
    if (shape == L"circle") stroke.brush.shape = MapData::TerrainBrushShape::Circle;
    else if (shape == L"square") stroke.brush.shape = MapData::TerrainBrushShape::Square;
    else { error = "--pathing-stroke shape must be circle or square"; return std::nullopt; }
    stroke.brush.size = *size;
    stroke.brush.value = value == L"true";
    stroke.points.push_back({*x, *y});
    return stroke;
}

// 实际规则坡道使用世界坐标，保留默认笔刷字段；规范点由共用Core检查，不在CLI吸附。
std::optional<Services::MapEditTerrainStroke> ParseNativeRamp(
    wchar_t** argv, int index, bool straight, std::string& error) {
    const auto x = ParseNumber<double>(argv[index + 1]);
    const auto y = ParseNumber<double>(argv[index + 2]);
    const std::wstring_view value(argv[index + 3]);
    constexpr double maximumCoordinate = 16777216;
    if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)
        || std::abs(*x) > maximumCoordinate || std::abs(*y) > maximumCoordinate
        || (value != L"true" && value != L"false")) {
        error = std::string(straight ? "--straight-ramp" : "--corner-ramp")
            + " requires finite world x/y within +/-16777216 and true or false";
        return std::nullopt;
    }
    Services::MapEditTerrainStroke stroke;
    stroke.pointSpace = Services::MapEditPointSpace::World;
    stroke.brush.kind = straight ? MapData::TerrainBrushKind::StraightRamp : MapData::TerrainBrushKind::CornerRamp;
    stroke.brush.value = value == L"true";
    stroke.points.push_back({*x, *y});
    return stroke;
}

// --cliff-stroke <circle|square> <vertex-x> <vertex-y> <size> <slot> <-1|0|1> <seed>
// --cliff-texture <circle|square> <vertex-x> <vertex-y> <size> <slot>
std::optional<Services::MapEditTerrainStroke> ParseCliffStroke(
    wchar_t** argv, int index, bool textureOnly, std::string& error) {
    const auto x = ParseNumber<std::uint32_t>(argv[index + 2]);
    const auto y = ParseNumber<std::uint32_t>(argv[index + 3]);
    const auto size = ParseNumber<std::uint32_t>(argv[index + 4]);
    const auto slot = ParseNumber<std::uint32_t>(argv[index + 5]);
    if (!x || !y) { error = "cliff stroke requires uint32 vertex indices"; return std::nullopt; }
    if (!size || *size < 1 || *size > 8 || !slot || *slot > 14) {
        error = "cliff stroke requires size 1..8 and cliff slot 0..14"; return std::nullopt;
    }
    Services::MapEditTerrainStroke stroke;
    stroke.brush.kind = textureOnly ? MapData::TerrainBrushKind::CliffTexture : MapData::TerrainBrushKind::CliffLevel;
    const std::wstring_view shape(argv[index + 1]);
    if (shape == L"circle") stroke.brush.shape = MapData::TerrainBrushShape::Circle;
    else if (shape == L"square") stroke.brush.shape = MapData::TerrainBrushShape::Square;
    else { error = "cliff stroke shape must be circle or square"; return std::nullopt; }
    stroke.brush.size = *size;
    stroke.brush.cliffTexture = static_cast<std::uint8_t>(*slot);
    if (!textureOnly) {
        const auto delta = ParseNumber<std::int32_t>(argv[index + 6]);
        const auto seed = ParseNumber<std::uint32_t>(argv[index + 7]);
        if (!delta || *delta < -1 || *delta > 1 || !seed) {
            error = "cliff stroke requires level delta -1..1 and uint32 seed"; return std::nullopt;
        }
        stroke.brush.levelDelta = *delta;
        stroke.brush.seed = *seed;
    }
    stroke.pointSpace = Services::MapEditPointSpace::TerrainVertex;
    stroke.points.push_back({static_cast<double>(*x), static_cast<double>(*y)});
    return stroke;
}

// --water-stroke <shallow|deep> <circle|square> <vertex-x> <vertex-y>
//                <size-1..8> <cliff-slot-0..14> <seed-u32> <enforce-limits:true|false>
std::optional<Services::MapEditTerrainStroke> ParseWaterStroke(wchar_t** argv, int index, std::string& error) {
    MapData::TerrainWaterStrokeOptions water;
    const std::wstring_view kind(argv[index + 1]), shape(argv[index + 2]), enforce(argv[index + 8]);
    if (kind == L"shallow") water.kind = MapData::TerrainWaterBrushKind::Shallow;
    else if (kind == L"deep") water.kind = MapData::TerrainWaterBrushKind::Deep;
    else { error = "water stroke kind must be shallow or deep"; return std::nullopt; }
    if (shape == L"circle") water.shape = MapData::TerrainBrushShape::Circle;
    else if (shape == L"square") water.shape = MapData::TerrainBrushShape::Square;
    else { error = "water stroke shape must be circle or square"; return std::nullopt; }
    const auto x = ParseNumber<std::uint32_t>(argv[index + 3]);
    const auto y = ParseNumber<std::uint32_t>(argv[index + 4]);
    const auto size = ParseNumber<std::uint32_t>(argv[index + 5]);
    const auto cliff = ParseNumber<std::uint32_t>(argv[index + 6]);
    const auto seed = ParseNumber<std::uint32_t>(argv[index + 7]);
    if (!x || !y || !size || *size < 1 || *size > 8 || !cliff || *cliff > 14 || !seed) {
        error = "water stroke needs uint32 vertex indices and seed, size 1..8, and cliff slot 0..14";
        return std::nullopt;
    }
    if (enforce != L"true" && enforce != L"false") {
        error = "water stroke enforce-limits must be true or false"; return std::nullopt;
    }
    water.size = *size;
    water.cliffTexture = static_cast<std::uint8_t>(*cliff);
    water.randomSeed = *seed;
    water.enforceWaterLimits = enforce == L"true";
    Services::MapEditTerrainStroke stroke;
    stroke.waterBrush = water;
    stroke.pointSpace = Services::MapEditPointSpace::TerrainVertex;
    stroke.points.push_back({static_cast<double>(*x), static_cast<double>(*y)});
    return stroke;
}

} // namespace

int RunMapEditSave(int argc, wchar_t** argv) {
    if (argc < 9) return Invalid("expected a source, bound SHA-256 values, roots, candidate, and one edit operation");
    Services::MapEditSaveRequest request;
    request.sourceMap = AbsolutePathArgument(argv[2]);
    request.expectedSourceSha256 = Utf8Argument(argv[3]);
    request.expectedTerrainSha256 = Utf8Argument(argv[4]);
    if (request.expectedTerrainSha256 == "-") request.expectedTerrainSha256.clear();
    request.toolRoot = AbsolutePathArgument(argv[5]);
    request.gameRoot = AbsolutePathArgument(argv[6]);
    request.targetCandidate = AbsolutePathArgument(argv[7]);
    std::vector<Services::MapEditPlacementSource> copySources;
    std::optional<std::array<float, 3>> copyOffset;
    bool placementMargin = false;
    std::optional<Services::MapEditPlacementTransform> rotation;
    std::size_t retainedTriggerTextBytes = 0;
    std::optional<std::string> runtimeMode, runtimePackage;
    bool approveRuntime = false, purposeSpecified = false, saveTimings = false;
    for (int index = 8; index < argc;) {
        const std::wstring_view flag(argv[index]);
        std::string error;
        if (flag == L"--save-timings") {
            if (saveTimings) return Invalid("--save-timings cannot be repeated");
            saveTimings = true; ++index;
        } else if (flag == L"--lua-folder") {
            if (index + 1 >= argc || !request.luaFolderOverride.empty()) return Invalid("--lua-folder needs one directory");
            request.luaFolderOverride = AbsolutePathArgument(argv[index + 1]); index += 2;
        } else if (flag == L"--confirm-lua-deletions") {
            if (index + 1 >= argc || !request.luaFolderDeletionApproval.empty()) return Invalid("--confirm-lua-deletions needs one reviewed SHA");
            request.luaFolderDeletionApproval = Utf8Argument(argv[index + 1]); index += 2;
        } else if (flag == L"--in-process-only") {
            if (request.inProcessOnly) return Invalid("--in-process-only cannot be repeated");
            request.inProcessOnly = true; ++index;
        } else if (flag == L"--accept-stock-functions") {
            if (request.acceptStockFunctions) return Invalid("--accept-stock-functions cannot be repeated");
            request.acceptStockFunctions = true; ++index;
        } else if (flag == L"--trigger-code-edit-file") {
            if (index + 1 >= argc || request.triggerCodeIdentity) return Invalid("代码身份编辑需要唯一JSON文件参数。");
            const auto bytes = IO::ReadFileBytes(argv[index + 1], 65536);
            if (!bytes.Succeeded()) { PrintDiagnostics(bytes.diagnostics); return 1; }
            auto parsed = Services::ParseTriggerCodeIdentityEdit({reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()});
            if (!parsed.Succeeded()) { PrintDiagnostics(parsed.diagnostics); return 1; }
            request.triggerCodeIdentity = std::move(*parsed.value); index += 2;
        } else if (flag == L"--settings-custom-edit-file") {
            if (index + 1 >= argc || request.settingsCustomEdits) return Invalid("custom settings requires one JSON file and cannot repeat");
            const auto bytes = IO::ReadFileBytes(argv[index + 1], 1024 * 1024);
            if (!bytes.Succeeded()) { PrintDiagnostics(bytes.diagnostics); return 1; }
            auto parsed = Services::ParseMapCustomSettingsEdit({reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()});
            if (!parsed.Succeeded()) { PrintDiagnostics(parsed.diagnostics); return 1; }
            request.settingsCustomEdits = std::move(*parsed.value); index += 2;
        } else if (flag == L"--rebuild-shadows") {
            if (request.rebuildTerrainShadow) return Invalid("--rebuild-shadows may appear only once");
            request.rebuildTerrainShadow = true;
            ++index;
        } else if (flag == L"--runtime-mode" || flag == L"--runtime-package") {
            auto& value = flag == L"--runtime-mode" ? runtimeMode : runtimePackage;
            if (index + 1 >= argc || value) return Invalid("runtime mode/package requires one value and cannot be repeated");
            value = Utf8Argument(argv[index + 1]); index += 2;
        } else if (flag == L"--approve-native-runtime") {
            if (approveRuntime) return Invalid("native runtime approval cannot be repeated");
            approveRuntime = true; ++index;
        } else if (flag == L"--runtime-purpose") {
            if (index + 1 >= argc || purposeSpecified) return Invalid("runtime purpose requires one value and cannot be repeated");
            const auto purpose = Services::ParseMapRuntimeSavePurpose(Utf8Argument(argv[index + 1]));
            if (!purpose) return Invalid("runtime purpose must be normal, internal_validation or test_run");
            request.runtime.purpose = *purpose; purposeSpecified = true; index += 2;
        } else if (flag == L"--ui-root") {
            if (index + 1 >= argc || argv[index + 1][0] == L'\0' || !request.uiRoot.empty())
                return Invalid("--ui-root requires one nonempty UI data root");
            request.uiRoot = AbsolutePathArgument(argv[index + 1]);
            index += 2;
        } else if (flag == L"--lua-map-target") {
            if (index + 1 >= argc || argv[index + 1][0] == L'\0' || request.luaTarget)
                return Invalid("--lua-map-target requires one absolute configuration path and may appear only once");
            auto target = Services::LoadLuaMapTargetConfiguration(argv[index + 1]);
            if (!target.Succeeded() || !target.value) { PrintDiagnostics(target.diagnostics); return 2; }
            request.luaTarget = std::move(*target.value);
            index += 2;
        } else if (flag == L"--source-encoding") {
            if (index + 2 >= argc || request.sourceEncodings.size() >= 1024)
                return Invalid("--source-encoding requires an absolute source path and utf8|gbk; at most 1024 declarations");
            auto declaration = Services::ParseScriptSourceEncodingDeclaration(argv[index + 1], Utf8Argument(argv[index + 2]));
            if (!declaration.Succeeded() || !declaration.value) { PrintDiagnostics(declaration.diagnostics); return 2; }
            request.sourceEncodings.push_back(std::move(*declaration.value));
            index += 3;
        } else if (flag == L"--include-access") {
            if (index + 4 >= argc || request.includeAccess.size() >= 128)
                return Invalid("--include-access requires absolute path, directory|file, utf8|gbk|auto and required|optional; at most 128 declarations");
            const std::wstring_view requirement(argv[index + 4]);
            if (requirement != L"required" && requirement != L"optional")
                return Invalid("include access requirement must be required or optional");
            auto declaration = Services::ParseScriptIncludeAccessDeclaration(argv[index + 1],
                Utf8Argument(argv[index + 2]), Utf8Argument(argv[index + 3]), requirement == L"required");
            if (!declaration.Succeeded() || !declaration.value) { PrintDiagnostics(declaration.diagnostics); return 2; }
            request.includeAccess.push_back(std::move(*declaration.value));
            index += 5;
        } else if (flag == L"--layer") {
            if (index + 1 >= argc || argv[index + 1][0] == L'\0') return Invalid("--layer requires a nonempty id");
            if (!request.effectiveLayers) request.effectiveLayers.emplace();
            if (request.effectiveLayers->size() >= 128) return Invalid("at most 128 layers are allowed");
            request.effectiveLayers->push_back(Utf8Argument(argv[index + 1]));
            index += 2;
        } else if (flag == L"--trigger-identity") {
            if (index + 3 >= argc || (request.triggerEdits && !request.triggerEdits->expectedWtgSha256.empty()))
                return Invalid("--trigger-identity requires one WTG, WCT and Catalog SHA triple");
            if (!request.triggerEdits) request.triggerEdits.emplace();
            request.triggerEdits->expectedWtgSha256 = Utf8Argument(argv[index + 1]);
            request.triggerEdits->expectedWctSha256 = Utf8Argument(argv[index + 2]);
            request.triggerEdits->expectedCatalogSha256 = Utf8Argument(argv[index + 3]);
            index += 4;
        } else if (flag == L"--remove-eca" || flag == L"--set-eca-enabled") {
            const bool setEnabled = flag == L"--set-eca-enabled";
            if (index + (setEnabled ? 11 : 10) >= argc)
                return Invalid("ECA edit requires trigger/eca/parent IDs, kind/function/enabled/child, counts and span SHA");
            if (!request.triggerEdits) request.triggerEdits.emplace();
            if (request.triggerEdits->operations.size() >= Trigger::kMaxTriggerEditOperations)
                return Invalid("at most 256 trigger operations are allowed");
            auto target = ParseTriggerEcaTarget(argv, index, error);
            if (!target) return Invalid(error);
            if (setEnabled) {
                const auto value = ParseNumber<std::int32_t>(argv[index + 11]);
                if (!value || (*value != 0 && *value != 1)) return Invalid("new enabled must be 0 or 1");
                request.triggerEdits->operations.emplace_back(Trigger::TriggerSetEcaEnabledEdit{std::move(*target), *value != 0});
            } else request.triggerEdits->operations.emplace_back(Trigger::TriggerRemoveEcaEdit{std::move(*target)});
            index += setEnabled ? 12 : 11;
        } else if (flag == L"--set-argument") {
            if (index + 8 >= argc) return Invalid("--set-argument needs trigger/owner/argument IDs, old kind/value/type, new kind/value");
            const auto trigger = ParseNumber<std::uint64_t>(argv[index + 1]), owner = ParseNumber<std::uint64_t>(argv[index + 2]),
                argument = ParseNumber<std::uint64_t>(argv[index + 3]);
            const auto before = ParseNumber<std::int32_t>(argv[index + 4]), after = ParseNumber<std::int32_t>(argv[index + 7]);
            if (!trigger || !owner || !argument || !before || !after) return Invalid("invalid argument identities or kinds");
            if (!request.triggerEdits) request.triggerEdits.emplace();
            request.triggerEdits->operations.emplace_back(Trigger::TriggerSetArgumentEdit{*trigger, *owner, *argument, *before,
                Utf8Argument(argv[index + 5]), Utf8Argument(argv[index + 6]), *after, Utf8Argument(argv[index + 8])});
            index += 9;
        } else if (flag == L"--append-root") {
            if (index + 5 >= argc) return Invalid("--append-root needs trigger ID, complete roots CSV, span SHA, kind and function");
            auto target = ParseGuiTarget(argv, index + 1, error);
            if (!target) return Invalid(error);
            const std::wstring_view kindText(argv[index + 4]);
            const auto kind = kindText == L"event" ? Trigger::UiDefinitionKind::Event
                : kindText == L"condition" ? Trigger::UiDefinitionKind::Condition
                : kindText == L"action" ? Trigger::UiDefinitionKind::Action : Trigger::UiDefinitionKind::Unknown;
            if (kind == Trigger::UiDefinitionKind::Unknown) return Invalid("root kind must be event/condition/action");
            if (!request.triggerEdits) request.triggerEdits.emplace();
            request.triggerEdits->operations.emplace_back(Trigger::TriggerAppendRootEdit{std::move(*target), kind, Utf8Argument(argv[index + 5])});
            index += 6;
        } else if (flag == L"--set-global-code" || flag == L"--set-custom-text" || flag == L"--convert-custom-text") {
            const bool global = flag == L"--set-global-code", convert = flag == L"--convert-custom-text";
            const int argumentCount = global ? 4 : convert ? 7 : 5;
            if (index + argumentCount >= argc) return Invalid("text edit requires original encoding and UTF-8/encoded SHA plus UTF-8 file; GUI conversion also complete roots/span");
            const int expectationIndex = index + (global ? 1 : convert ? 4 : 2);
            const auto expected = ParseTextExpectation(argv, expectationIndex, error);
            const auto text = ReadUtf8Text(argv[expectationIndex + 3], error);
            if (!expected || !text) return Invalid(error);
            if (text->size() > kScriptTotalBytes - retainedTriggerTextBytes) return Invalid("trigger text files exceed 512 MiB in total");
            retainedTriggerTextBytes += text->size();
            if (!request.triggerEdits) request.triggerEdits.emplace();
            if (global) request.triggerEdits->operations.emplace_back(Trigger::TriggerSetGlobalCodeEdit{*expected, *text});
            else if (convert) {
                auto target = ParseGuiTarget(argv, index + 1, error);
                if (!target) return Invalid(error);
                request.triggerEdits->operations.emplace_back(Trigger::TriggerConvertCustomTextEdit{std::move(*target), *expected, *text});
            } else {
                const auto trigger = ParseNumber<std::uint64_t>(argv[index + 1]);
                if (!trigger || !*trigger) return Invalid("custom text needs an existing custom trigger ID");
                request.triggerEdits->operations.emplace_back(Trigger::TriggerSetCustomTextEdit{*trigger, *expected, *text});
            }
            index += argumentCount + 1;
        } else if (flag == L"--field") {
            if (index + 7 >= argc) return Invalid("--field requires seven arguments");
            if (request.fieldEdits.size() >= MapData::kMaxMapFieldEdits) return Invalid("at most 32 field edits are allowed");
            auto operation = ParseField(argv, index, error);
            if (!operation) return Invalid(error);
            request.fieldEdits.push_back(std::move(*operation));
            index += 8;
        } else if (flag == L"--terrain-slot-replace" || flag == L"--terrain-slot-append" || flag == L"--terrain-tile-remap") {
            const bool append = flag == L"--terrain-slot-append", remap = flag == L"--terrain-tile-remap";
            const int count = append ? 3 : 4;
            if (index + count >= argc) return Invalid("terrain slot command requires table, zero-based slot/expected-count, and rawcode(s)");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 terrain commands are allowed");
            const auto table = Services::ParseTerrainTextureTable(Utf8Argument(argv[index + 1]));
            const auto slot = ParseNumber<std::uint32_t>(argv[index + 2]);
            if (!table.Succeeded() || !table.value || !slot) return Invalid("terrain slot needs ground|cliff and an unsigned integer slot/expected-count");
            Services::TerrainTextureSlotCommand command{append ? Services::TerrainTextureSlotOperation::Append
                    : remap ? Services::TerrainTextureSlotOperation::Remap : Services::TerrainTextureSlotOperation::Replace,
                *table.value, *slot, append ? std::string{} : Utf8Argument(argv[index + 3]), Utf8Argument(argv[index + count])};
            const auto normalized = Services::NormalizeTerrainTextureSlotCommand(command);
            if (!normalized.Succeeded()) return Invalid(normalized.diagnostics.front().message);
            Services::MapEditTerrainStroke stroke; stroke.textureSlot = std::move(command);
            request.terrainStrokes.push_back(std::move(stroke)); index += count + 1;
        } else if (flag == L"--terrain-copy") {
            if (index + 6 >= argc) return Invalid("--terrain-copy requires source x/y, width/height, destination x/y cell indices");
            if (!request.terrainStrokes.empty()) return Invalid("--terrain-copy must be the only terrain command");
            std::array<std::uint32_t, 6> values{};
            for (std::size_t item = 0; item < values.size(); ++item) {
                const auto value = ParseNumber<std::uint32_t>(argv[index + 1 + static_cast<int>(item)]);
                if (!value || *value > 2048) return Invalid("--terrain-copy indices must be integers within 0..2048");
                values[item] = *value;
            }
            if (!values[2] || !values[3] || values[2] > MapData::TerrainBlockMaximumSide || values[3] > MapData::TerrainBlockMaximumSide
                || values[0] + values[2] > 2048 || values[1] + values[3] > 2048
                || values[4] + values[2] > 2048 || values[5] + values[3] > 2048)
                return Invalid("--terrain-copy requires nonempty source and destination cell rectangles within 0..2048, at most 256 cells per side");
            Services::MapEditTerrainStroke copy;
            copy.blockPaste = MapData::MakeTerrainBlockPasteIntent(
                {values[0], values[1], values[0] + values[2], values[1] + values[3]}, {values[4], values[5]}, {});
            request.terrainStrokes.push_back(std::move(copy)); index += 7;
        } else if (flag == L"--terrain-copy-rotate" || flag == L"--terrain-copy-mirror") {
            // 朝向只修饰紧邻的--terrain-copy；先东西翻转，再俯视逆时针转90度倍数。
            if (request.terrainStrokes.size() != 1 || !request.terrainStrokes.back().blockPaste)
                return Invalid("--terrain-copy-rotate/--terrain-copy-mirror must follow --terrain-copy");
            auto& block = *request.terrainStrokes.back().blockPaste;
            auto orientation = block.orientation;
            if (flag == L"--terrain-copy-mirror") { orientation.mirrorX = true; index += 1; }
            else {
                if (index + 1 >= argc) return Invalid("--terrain-copy-rotate requires 0..3 counterclockwise quarter turns");
                const auto turns = ParseNumber<std::uint32_t>(argv[index + 1]);
                if (!turns || *turns > 3) return Invalid("--terrain-copy-rotate requires 0..3 counterclockwise quarter turns");
                orientation.quarterTurns = static_cast<std::uint8_t>(*turns); index += 2;
            }
            block = MapData::MakeTerrainBlockPasteIntent(block.sourceCells, block.destinationVertex, {}, orientation);
            const auto target = MapData::TerrainBlockPasteTarget(block);
            if (target.x1 > 2048 || target.y1 > 2048)
                return Invalid("--terrain-copy rotated destination rectangle must stay within 0..2048");
        } else if (flag == L"--terrain-resize") {
            if (index + 4 >= argc) return Invalid("--terrain-resize requires west south east north relative cell edges");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 terrain strokes are allowed");
            const auto west = ParseNumber<std::int32_t>(argv[index + 1]), south = ParseNumber<std::int32_t>(argv[index + 2]),
                east = ParseNumber<std::int32_t>(argv[index + 3]), north = ParseNumber<std::int32_t>(argv[index + 4]);
            if (!west || !south || !east || !north || *west >= *east || *south >= *north)
                return Invalid("--terrain-resize needs a nonempty signed integer half-open cell rectangle relative to the current southwest corner");
            Services::MapEditTerrainStroke resize;
            resize.resize = MapData::TerrainResizeIntent{MapData::kTerrainResizeMovesPlayable, {*west, *south, *east, *north}};
            request.terrainStrokes.push_back(std::move(resize)); index += 5;
        } else if (flag == L"--terrain-resize-keep-playable") {
            // 只修饰紧邻的--terrain-resize：可玩范围留在原来的世界位置。
            if (request.terrainStrokes.empty() || !request.terrainStrokes.back().resize)
                return Invalid("--terrain-resize-keep-playable must follow --terrain-resize");
            request.terrainStrokes.back().resize->algorithm = MapData::kTerrainResizeKeepsPlayable; index += 1;
        } else if (flag == L"--terrain-heightfield") {
            if (index + 3 >= argc) return Invalid("--terrain-heightfield requires <heightfield.json> <cliff-level 0..14> <sink>");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 terrain strokes are allowed");
            const auto level = ParseNumber<std::uint32_t>(argv[index + 2]);
            const auto sink = ParseNumber<double>(argv[index + 3]);
            if (!level || *level > 14 || !sink || !std::isfinite(*sink) || std::abs(*sink) > 65536)
                return Invalid("--terrain-heightfield needs cliff level 0..14 and a finite sink in world units");
            auto source = MapData::ReadTerrainHeightfield(AbsolutePathArgument(argv[index + 1]));
            if (!source.Succeeded() || !source.value) { PrintDiagnostics(source.diagnostics); return 2; }
            Services::MapEditTerrainStroke stroke;
            stroke.heightfield = Services::MapEditHeightfieldImport{std::move(*source.value),
                {static_cast<std::uint8_t>(*level), static_cast<float>(*sink)}};
            request.terrainStrokes.push_back(std::move(stroke)); index += 4;
        } else if (flag == L"--placements") {
            if (index + 1 >= argc) return Invalid("--placements requires <placements.json>");
            if (request.placementImport) return Invalid("--placements may appear only once");
            auto manifest = MapData::ReadPlacementManifest(AbsolutePathArgument(argv[index + 1]));
            if (!manifest.Succeeded() || !manifest.value) { PrintDiagnostics(manifest.diagnostics); return 2; }
            request.placementImport = std::make_shared<const MapData::PlacementManifest>(std::move(*manifest.value));
            index += 2;
        } else if (flag == L"--placements-standpoint") {
            if (index + 3 >= argc) return Invalid("--placements-standpoint requires x y z world coordinates");
            if (request.placementBounds.standpoint) return Invalid("--placements-standpoint may appear only once");
            const auto x = ParseNumber<double>(argv[index + 1]), y = ParseNumber<double>(argv[index + 2]);
            const auto z = ParseNumber<double>(argv[index + 3]);
            if (!x || !y || !z || !std::isfinite(*x) || !std::isfinite(*y) || !std::isfinite(*z))
                return Invalid("--placements-standpoint requires finite x y z world coordinates");
            request.placementBounds.standpoint = std::array<double, 3>{*x, *y, *z}; index += 4;
        } else if (flag == L"--placements-margin") {
            const auto margin = index + 1 < argc ? ParseNumber<double>(argv[index + 1]) : std::nullopt;
            if (!margin || !std::isfinite(*margin) || *margin <= 0 || *margin > Services::PlacementImportMaximumStandpointMargin)
                return Invalid("--placements-margin requires a world distance above 0 and at most 1000000");
            request.placementBounds.margin = *margin; placementMargin = true; index += 2;
        } else if (flag == L"--placements-widen-bounds") {
            request.placementBounds.widen = true; index += 1;
        } else if (flag == L"--terrain-heightfield-follow") {
            if (request.terrainStrokes.empty() || !request.terrainStrokes.back().heightfield)
                return Invalid("--terrain-heightfield-follow must follow --terrain-heightfield");
            request.terrainStrokes.back().followDoodads = true; index += 1;
        } else if (flag == L"--terrain-bounds") {
            if (index + 4 >= argc) return Invalid("--terrain-bounds requires west south east north cell indices");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 terrain strokes are allowed");
            const auto west = ParseNumber<std::uint32_t>(argv[index + 1]), south = ParseNumber<std::uint32_t>(argv[index + 2]),
                east = ParseNumber<std::uint32_t>(argv[index + 3]), north = ParseNumber<std::uint32_t>(argv[index + 4]);
            if (!west || !south || !east || !north || *west >= *east || *south >= *north || *east > 2048 || *north > 2048)
                return Invalid("--terrain-bounds needs a nonempty integer half-open cell rectangle within 0..2048");
            Services::MapEditTerrainStroke bounds;
            bounds.bounds = MapData::TerrainBoundsEditIntent{{*west, *south, *east, *north}};
            request.terrainStrokes.push_back(std::move(bounds)); index += 5;
        } else if (flag == L"--remove-water") {
            if (index + 4 >= argc) return Invalid("--remove-water requires shape, vertex x/y, and radius");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParseRemoveWater(argv, index, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += 5;
        } else if (flag == L"--pathing-stroke") {
            if (index + 6 >= argc)
                return Invalid("--pathing-stroke requires blocked type, shape, world x/y, size, and true or false");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParsePathingStroke(argv, index, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += 7;
        } else if (flag == L"--stroke") {
            if (index + 6 >= argc) return Invalid("--stroke requires six arguments");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParseStroke(argv, index, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += 7;
        } else if (flag == L"--corner-ramp" || flag == L"--straight-ramp") {
            const bool straight = flag == L"--straight-ramp";
            if (index + 3 >= argc) return Invalid(std::string(straight ? "--straight-ramp" : "--corner-ramp")
                + " requires world x, world y, and true or false");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParseNativeRamp(argv, index, straight, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += 4;
        } else if (flag == L"--cliff-stroke" || flag == L"--cliff-texture") {
            const bool textureOnly = flag == L"--cliff-texture";
            const int count = textureOnly ? 5 : 7;
            if (index + count >= argc) return Invalid(textureOnly
                ? "--cliff-texture requires five arguments" : "--cliff-stroke requires seven arguments");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParseCliffStroke(argv, index, textureOnly, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += count + 1;
        } else if (flag == L"--water-stroke") {
            if (index + 8 >= argc) return Invalid("--water-stroke requires eight arguments");
            if (request.terrainStrokes.size() >= 128) return Invalid("at most 128 ordered strokes are allowed");
            auto stroke = ParseWaterStroke(argv, index, error);
            if (!stroke) return Invalid(error);
            request.terrainStrokes.push_back(std::move(*stroke));
            index += 9;
        } else if (flag == L"--copy-source") {
            if (index + 4 >= argc) return Invalid("--copy-source requires file, row, row key, and member SHA");
            if (copySources.size() >= 4096) return Invalid("at most 4096 placements may be copied");
            auto source = ParsePlacementSource(argv, index + 1, error);
            if (!source) return Invalid(error);
            copySources.push_back(std::move(*source));
            index += 5;
        } else if (flag == L"--copy-offset") {
            if (index + 3 >= argc || copyOffset) return Invalid("--copy-offset requires one x/y/z triple");
            const auto x = ParseNumber<float>(argv[index + 1]);
            const auto y = ParseNumber<float>(argv[index + 2]);
            const auto z = ParseNumber<float>(argv[index + 3]);
            if (!x || !y || !z) return Invalid("--copy-offset needs three finite world-coordinate numbers");
            copyOffset = std::array<float, 3>{*x, *y, *z};
            index += 4;
        } else if (flag == L"--rotate") {
            if (index + 5 >= argc || rotation) return Invalid("--rotate requires one file, row, row key, member SHA, and degrees");
            auto source = ParsePlacementSource(argv, index + 1, error);
            const auto degrees = ParseNumber<float>(argv[index + 5]);
            if (!source || !degrees || !std::isfinite(*degrees) || *degrees < 0 || *degrees >= 360)
                return Invalid("--rotate needs a bound placement and finite degrees in [0, 360)");
            rotation = Services::MapEditPlacementTransform{
                std::move(*source), static_cast<float>(double(*degrees) * std::numbers::pi_v<double> / 180.0)};
            index += 6;
        } else {
            return Invalid("unknown map-edit-save option; use one published field, terrain, placement or trigger edit");
        }
        if (request.triggerEdits && request.triggerEdits->operations.size() > Trigger::kMaxTriggerEditOperations)
            return Invalid("at most 256 trigger operations are allowed");
    }
    if (request.terrainStrokes.size() != 1 && std::any_of(request.terrainStrokes.begin(), request.terrainStrokes.end(),
            [](const auto& command) { return command.blockPaste.has_value(); }))
        return Invalid("--terrain-copy must be the only terrain command");
    if ((!copySources.empty() || copyOffset) && (!copySources.size() || !copyOffset || rotation))
        return Invalid("group copy requires --copy-source and --copy-offset and cannot mix with --rotate");
    if ((request.placementBounds.standpoint || request.placementBounds.widen || placementMargin) && !request.placementImport)
        return Invalid("--placements-standpoint, --placements-margin and --placements-widen-bounds need --placements");
    if (request.placementBounds.widen && !request.placementBounds.standpoint)
        return Invalid("--placements-widen-bounds needs --placements-standpoint");
    if (rotation) request.placementEdit = std::move(*rotation);
    else if (copyOffset) request.placementEdit = Services::MapEditPlacementCopy{std::move(copySources), *copyOffset};
    if (runtimeMode || runtimePackage || approveRuntime) {
        if (!runtimeMode || (*runtimeMode != "automatic" && *runtimeMode != "enabled" && *runtimeMode != "disabled"))
            return Invalid("runtime settings require automatic, enabled or disabled mode");
        request.runtime.decision = Services::MapRuntimeDecision{{*runtimeMode == "automatic" ? Services::MapRuntimeMode::Automatic
            : *runtimeMode == "enabled" ? Services::MapRuntimeMode::Enabled : Services::MapRuntimeMode::Disabled,
            runtimePackage.value_or("")}, approveRuntime};
    }
    const auto runtimeSources = Services::LoadInstalledMapRuntimeSources(CurrentInstallationRoot());
    if (runtimeSources.Succeeded()) request.runtimePackageSources = *runtimeSources.value;
    else request.runtimeCatalogDiagnostics = runtimeSources.diagnostics;
    if (request.terrainStrokes.empty() && request.fieldEdits.empty()
        && std::holds_alternative<std::monostate>(request.placementEdit) && !request.triggerEdits
        && !request.rebuildTerrainShadow && !request.runtime.decision && !request.settingsCustomEdits && !request.triggerCodeIdentity
        && !request.placementImport)
        return Invalid("at least one bounded edit operation is required");
    const auto timingStart = std::chrono::steady_clock::now();
    std::mutex timingMutex;
    Services::MapSaveService::Progress timingProgress;
    if (saveTimings) timingProgress = Services::Detail::SaveTimingObserver{[&](std::string_view event) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - timingStart).count();
        const std::lock_guard lock(timingMutex);
        std::cerr << (event.starts_with("save-timing.") ? "save_timing_event=" : "save_progress_event=")
            << elapsed << '|' << event << '\n';
    }};
    auto saved = Services::SaveMapEditCandidate(request, timingProgress);
    PrintDiagnostics(saved.diagnostics);
    if (!saved.Succeeded() || !saved.value) return 1;
    const auto& receipt = *saved.value;
    std::cout << "runtime_purpose=" << Services::MapRuntimeSavePurposeName(receipt.runtimePurpose)
        << "\nruntime_packaged=" << (receipt.runtimePackaged ? "true" : "false") << '\n';
    std::cout << "candidate=" << Utf8Argument(receipt.candidate.wstring())
              << "\nsource_sha256=" << receipt.sourceSha256
              << "\ncandidate_sha256=" << receipt.candidateSha256
              << "\noriginal_terrain_sha256=" << receipt.originalTerrainSha256
              << "\nsaved_terrain_sha256=" << receipt.savedTerrainSha256
              << "\nsaved_pathing_sha256=" << receipt.savedPathingSha256
              << "\nmember_count=" << receipt.memberCount
              << "\napplied_strokes=" << receipt.appliedStrokeCount
              << "\napplied_field_edits=" << receipt.appliedFieldEditCount
              << "\napplied_settings_custom_edits=" << receipt.appliedSettingsCustomEditCount
              << "\napplied_placements=" << receipt.appliedPlacementCount
              << "\nedited_member_count=" << receipt.editedMembers.size();
    for (std::size_t index = 0; index < receipt.editedMembers.size(); ++index) {
        const auto& member = receipt.editedMembers[index];
        std::cout << "\nedited_member_" << index << '=' << member.name
                  << "\nedited_member_" << index << "_original_sha256=" << member.originalSha256
                  << "\nedited_member_" << index << "_saved_sha256=" << member.savedSha256;
    }
    if (receipt.placementImport) {
        const auto& report = *receipt.placementImport;
        std::cout << "\nplacement_import_files=" << report.files << "\nplacement_import_replaced_files=" << report.replacedFiles
            << "\nplacement_import_doodads=" << report.doodads << "\nplacement_import_fixed_height_doodads=" << report.fixedHeightDoodads
            << "\nplacement_import_units=" << report.units << "\nplacement_import_type_count=" << report.types.size();
        for (std::size_t index = 0; index < report.types.size(); ++index) {
            const auto& type = report.types[index];
            std::cout << "\nplacement_import_type_" << index << '=' << type.key << ','
                << (type.kind == MapData::PlacementManifestKind::Unit ? "unit" : "doodad") << ',' << type.rawcode
                << ',' << type.base << ',' << type.instances;
            if (type.kind == MapData::PlacementManifestKind::Doodad)
                std::cout << "\nplacement_import_type_" << index << "_bounds=" << (type.boundsChecked ? 1 : 0) << ','
                    << type.offMap << ',' << type.farFromStandpoint << ',' << type.both;
        }
        const auto& bounds = report.bounds;
        std::cout << "\nplacement_import_bounds_standpoint=";
        if (bounds.standpoint) std::cout << std::format("{:g},{:g},{:g}", (*bounds.standpoint)[0], (*bounds.standpoint)[1], (*bounds.standpoint)[2]);
        else std::cout << '-';
        std::cout << "\nplacement_import_bounds_margin=" << std::format("{:g}", bounds.margin)
            << "\nplacement_import_bounds_widen=" << (bounds.widenRequested ? 1 : 0)
            << "\nplacement_import_bounds_checked_instances=" << bounds.checkedInstances
            << "\nplacement_import_bounds_unchecked_instances=" << bounds.uncheckedInstances
            << "\nplacement_import_bounds_off_map=" << bounds.offMap << "\nplacement_import_bounds_far=" << bounds.farFromStandpoint
            << "\nplacement_import_bounds_both=" << bounds.both << "\nplacement_import_bounds_widened_models=" << bounds.widenedModels
            << "\nplacement_import_bounds_finding_count=" << bounds.findings.size();
        for (std::size_t index = 0; index < bounds.findings.size(); ++index) {
            const auto& finding = bounds.findings[index];
            const auto* problem = finding.problem == Services::PlacementBoundsProblem::Both ? "both"
                : finding.problem == Services::PlacementBoundsProblem::OffMap ? "off_map" : "far";
            std::cout << "\nplacement_import_bounds_finding_" << index << '=' << finding.instance << ','
                << report.types[finding.type].key << ',' << problem << ',' << std::format("{:.0f}", finding.clearance);
        }
        std::cout << "\nplacement_import_bounds_model_count=" << bounds.models.size();
        for (std::size_t index = 0; index < bounds.models.size(); ++index) {
            const auto& model = bounds.models[index];
            std::cout << "\nplacement_import_bounds_model_" << index << '=' << model.archivePath << ',' << (model.checked ? 1 : 0)
                << ',' << model.placements << ',' << model.offMap << ',' << model.farFromStandpoint << ',' << model.widenedExtents;
        }
        std::cout << "\nplacement_import_warning_count=" << report.warnings.size();
        for (std::size_t index = 0; index < report.warnings.size(); ++index)
            std::cout << "\nplacement_import_warning_" << index << '=' << report.warnings[index].code << ',' << report.warnings[index].message;
    }
    std::cout << "\nheightfield_count=" << receipt.heightfieldReports.size();
    for (std::size_t index = 0; index < receipt.heightfieldReports.size(); ++index) {
        const auto& report = receipt.heightfieldReports[index];
        const auto prefix = "\nheightfield_" + std::to_string(index);
        std::cout << prefix << "_imported_vertices=" << report.importedVertices
            << prefix << "_filled_vertices=" << report.filledVertices
            << prefix << "_outside_vertices=" << report.outsideVertices
            << prefix << "_height_min=" << report.minimumHeight << prefix << "_height_max=" << report.maximumHeight
            << prefix << "_storable_min=" << report.storableMinimum << prefix << "_storable_max=" << report.storableMaximum
            << prefix << "_clamped_low=" << report.clampedLow << prefix << "_clamped_high=" << report.clampedHigh;
        if (report.importedVertices)
            std::cout << prefix << "_covered_vertices=" << report.coveredBounds[0] << ',' << report.coveredBounds[1]
                << ',' << report.coveredBounds[2] << ',' << report.coveredBounds[3];
        if (report.clampedLow || report.clampedHigh)
            std::cout << prefix << "_clamped_vertices=" << report.clampedBounds[0] << ',' << report.clampedBounds[1]
                << ',' << report.clampedBounds[2] << ',' << report.clampedBounds[3];
        for (std::size_t sample = 0; sample < report.clampedSamples.size(); ++sample) {
            const auto& value = report.clampedSamples[sample];
            std::cout << prefix << "_clamped_" << sample << '=' << value.worldX << ',' << value.worldY << ',' << value.height;
        }
    }
    std::cout << "\nscript_backend_policy=" << (receipt.inProcessOnly ? "in_process_only" : "configured")
              << "\nopaque_script_member_count=" << receipt.opaqueScriptMembers.size();
    for (std::size_t index = 0; index < receipt.opaqueScriptMembers.size(); ++index) {
        const auto& member = receipt.opaqueScriptMembers[index];
        const auto prefix = "\nopaque_script_member_" + std::to_string(index);
        std::cout << prefix << '=' << member.name << prefix << "_original_bytes=" << member.originalBytes
            << prefix << "_saved_bytes=" << member.savedBytes << prefix << "_original_sha256=" << member.originalSha256
            << prefix << "_saved_sha256=" << member.savedSha256;
    }
    if (receipt.generatedMissingMinimap) {
        const auto& minimap = *receipt.generatedMissingMinimap;
        const bool declared = minimap.rangePolicy == Render::TerrainMinimapRangePolicy::DeclaredW3iMarginsExteriorMapEdge;
        const bool classic = minimap.rangePolicy == Render::TerrainMinimapRangePolicy::ClassicPlayable;
        std::cout << "\nminimap_action=" << (classic ? "generate_classic_playable"
                      : declared ? "generate_missing_declared_ground_only" : "generate_missing_ground_only")
                  << "\nminimap_range_policy=" << (classic ? "ClassicPlayable"
                      : declared ? "DeclaredW3iMarginsExteriorMapEdge" : "FullW3e")
                  << "\nminimap_blp_sha256=" << minimap.encodedBlpSha256
                  << "\nminimap_blp_bytes=" << minimap.encodedBlpBytes
                  << "\nminimap_decoded_mip0_rgba_sha256=" << minimap.decodedMip0RgbaSha256
                  << "\nminimap_width=" << minimap.width
                  << "\nminimap_height=" << minimap.height
                  << "\nminimap_mip_count=" << minimap.encodedMipCount
                  << "\nminimap_manifest_sha256=" << minimap.manifestSha256;
    }
    if (receipt.codeIdentity) std::cout << "\ncode_identity=" << Services::TriggerCodeIdentitySummaryJson(*receipt.codeIdentity,
        receipt.codeIdentityGraph ? &*receipt.codeIdentityGraph : nullptr)
        << "\npreview_only=" << (receipt.previewOnly ? "true" : "false");
    if (receipt.triggerEdits) std::cout << "\napplied_trigger_edits=" << receipt.triggerEdits->operationCount
        << "\nremoved_eca_count=" << receipt.triggerEdits->removedEcaCount
        << "\nremoved_argument_count=" << receipt.triggerEdits->removedArgumentCount
        << "\nenabled_change_count=" << receipt.triggerEdits->enabledChangeCount
        << "\nargument_change_count=" << receipt.triggerEdits->argumentChangeCount
        << "\nappended_root_count=" << receipt.triggerEdits->appendedRootCount
        << "\ntext_change_count=" << receipt.triggerEdits->textChangeCount
        << "\nconverted_gui_count=" << receipt.triggerEdits->convertedGuiCount;
    std::cout << "\nscript_seconds=" << receipt.scriptSeconds
              << "\nlayer_count=" << receipt.effectiveLayers.size();
    for (std::size_t layer = 0; layer < receipt.effectiveLayers.size(); ++layer)
        std::cout << "\nlayer_" << layer << '=' << receipt.effectiveLayers[layer];
    std::cout << "\noriginal_editor_validated=false\nruntime_validated=false\n";
    return 0;
}

int RunMapTriggerTextQuery(int argc, wchar_t** argv) {
    if (argc < 9) return Invalid("map-trigger-text requires source map, source SHA, UI root, global/trigger slot, trigger ID or 0, offset and limit");
    Services::MapTriggerTextQueryRequest request;
    request.sourceMap = AbsolutePathArgument(argv[2]); request.expectedSourceSha256 = Utf8Argument(argv[3]);
    request.uiRoot = AbsolutePathArgument(argv[4]);
    const std::wstring_view slot(argv[5]);
    if (slot == L"global") request.query.slot = Trigger::TriggerTextSlot::GlobalCode;
    else if (slot == L"trigger") request.query.slot = Trigger::TriggerTextSlot::TriggerCode;
    else return Invalid("text slot must be global or trigger");
    const auto trigger = ParseNumber<std::uint64_t>(argv[6]), offset = ParseNumber<std::uint64_t>(argv[7]),
        limit = ParseNumber<std::uint64_t>(argv[8]);
    if (!trigger || !offset || !limit || *offset > std::numeric_limits<std::size_t>::max()
        || *limit < 4 || *limit > 65536) return Invalid("invalid text identity, UTF-8 byte offset or 4..65536 byte limit");
    request.query.triggerId = *trigger; request.query.offset = static_cast<std::size_t>(*offset); request.query.limit = static_cast<std::size_t>(*limit);
    for (int index = 9; index < argc; index += 2) {
        if (index + 1 >= argc) return Invalid("text query option needs a value");
        const std::wstring_view flag(argv[index]);
        if (flag == L"--catalog-sha256" && !request.expectedCatalogSha256) request.expectedCatalogSha256 = Utf8Argument(argv[index + 1]);
        else if (flag == L"--layer") {
            if (!request.effectiveLayers) request.effectiveLayers.emplace();
            if (request.effectiveLayers->size() >= 128) return Invalid("at most 128 effective layers");
            request.effectiveLayers->push_back(Utf8Argument(argv[index + 1]));
        } else return Invalid("text query accepts only --catalog-sha256 or --layer");
    }
    const auto queried = Services::QueryMapTriggerText(request);
    PrintDiagnostics(queried.diagnostics);
    if (!queried.Succeeded() || !queried.value) return 1;
    const auto& receipt = *queried.value;
    const auto& page = receipt.page;
    std::cout << "source_sha256=" << receipt.sourceSha256 << "\nwtg_sha256=" << page.wtgSha256
        << "\nwct_sha256=" << page.wctSha256 << "\ncatalog_sha256=" << page.catalogSha256
        << "\nslot=" << (page.slot == Trigger::TriggerTextSlot::GlobalCode ? "global" : "trigger")
        << "\ntrigger_id=" << page.triggerId << "\nencoding=" << Trigger::TriggerEditEncodingName(page.encoding)
        << "\nutf8_sha256=" << page.utf8Sha256 << "\nencoded_sha256=" << page.encodedSha256
        << "\ncustom_text=" << (page.customText ? "true" : "false") << "\ntotal_bytes=" << page.totalBytes
        << "\noffset=" << page.offset << "\nnext_offset=" << page.nextOffset << "\ntext_utf8_hex=";
    constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char value : page.text) std::cout << hex[value >> 4] << hex[value & 15];
    std::cout << "\ngui_target_available=" << (receipt.guiTarget ? "true" : "false");
    if (receipt.guiTarget) {
        std::cout << "\nexpected_source_span_sha256=" << receipt.guiTarget->expectedSourceSpanSha256 << "\nexpected_root_ids=";
        for (std::size_t index = 0; index < receipt.guiTarget->expectedRootIds.size(); ++index) {
            if (index) std::cout << ',';
            std::cout << receipt.guiTarget->expectedRootIds[index];
        }
        if (receipt.guiTarget->expectedRootIds.empty()) std::cout << '-';
    }
    std::cout << "\nlayer_count=" << receipt.effectiveLayers.size();
    for (std::size_t index = 0; index < receipt.effectiveLayers.size(); ++index) std::cout << "\nlayer_" << index << '=' << receipt.effectiveLayers[index];
    std::cout << '\n';
    return 0;
}
