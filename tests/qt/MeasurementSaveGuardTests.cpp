#include "../../src/QtApp/MeasurementSaveGuard.h"
#include <chrono>
#include <fstream>
#include <iostream>

// --measure-world-save 的路径保护：只有测量副本能写回，路径给错时不碰原图。
int main() {
    namespace fs = std::filesystem;
    using War3Map::QtApp::MeasurementSaveRefusal;
    const auto root = fs::temp_directory_path()
        / ("audastra-measure-save-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    int failures = 0;
    const auto check = [&](bool ok, const char* what) { if (!ok) { ++failures; std::cerr << "FAILED " << what << '\n'; } };
    const auto write = [](const fs::path& path) { std::ofstream(path, std::ios::binary) << "map"; return path; };
    try {
        const auto run = root / "run", output = run / "measure", originals = root / "originals";
        fs::create_directories(output);
        fs::create_directories(originals);
        const auto original = write(originals / "original.w3x");
        check(MeasurementSaveRefusal(write(run / "copy.w3x"), output).empty(), "copy beside the output directory");
        check(MeasurementSaveRefusal(write(output / "inside.w3x"), output).empty(), "copy inside the output directory");
        check(MeasurementSaveRefusal(run / "copy.w3x", run / "not-created-yet").empty(), "output directory not created yet");
        check(MeasurementSaveRefusal(run / "copy.w3x", output / "").empty(), "trailing separator keeps the same parent");
        check(MeasurementSaveRefusal(originals / ".." / "run" / "copy.w3x", output).empty(), "resolved path is what counts");
        check(!MeasurementSaveRefusal(original, output).empty(), "original elsewhere is refused");
        check(!MeasurementSaveRefusal(run / ".." / "originals" / "original.w3x", output).empty(), "dotted path to the original is refused");
        check(!MeasurementSaveRefusal(write(root / "two-up.w3x"), output).empty(), "two levels up is refused");
        fs::create_directories(run / "nested");
        check(!MeasurementSaveRefusal(write(run / "nested" / "deep.w3x"), output).empty(), "sibling folder is refused");
        check(!MeasurementSaveRefusal(run / "missing.w3x", output).empty() && !MeasurementSaveRefusal({}, output).empty()
            && !MeasurementSaveRefusal(run / "copy.w3x", {}).empty(), "missing input is refused");
        std::error_code error;
        fs::create_hard_link(original, run / "hard.w3x", error);
        if (error) std::cout << "hard link not supported here, skipped\n";
        else check(!MeasurementSaveRefusal(run / "hard.w3x", output).empty(), "hard link to the original is refused");
        fs::create_symlink(original, run / "soft.w3x", error);
        if (error) std::cout << "symbolic link not permitted here, skipped\n";
        else check(!MeasurementSaveRefusal(run / "soft.w3x", output).empty(), "symbolic link to the original is refused");
    } catch (const std::exception& error) { ++failures; std::cerr << error.what() << '\n'; }
    std::error_code cleanup;
    fs::remove_all(root, cleanup);
    return failures ? 1 : 0;
}
