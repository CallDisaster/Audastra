#include "MatchIntake.h"

#include "War3MapCore/Collab/RoomMatch.h"

#include <Windows.h>

#include <array>
#include <chrono>
#include <cstdio>

namespace War3Map::QtCollab {
using namespace Collab;
namespace {
constexpr wchar_t kPrefix[] = L"match-";

[[nodiscard]] std::string Reason(const std::vector<Diagnostic>& diagnostics) { return diagnostics.empty() ? std::string("原因不明") : diagnostics.front().message; }
[[nodiscard]] bool SameFile(const MapFile& one, const MapFile& other) { return one.sha256 == other.sha256 && MatchExtension(one) == MatchExtension(other); }
} // namespace

class MatchFile final { // 收来的一份。占着它的时候谁也清不掉，不要了就没有了
public:
    MatchFile(const std::filesystem::path& folder, const MapFile& map) {
        std::uint64_t number = 0;
        FillRandom(&number, sizeof number);
        std::array<char, 17> text{};
        std::snprintf(text.data(), text.size(), "%016llx", static_cast<unsigned long long>(number));
        path_ = folder / (kPrefix + std::wstring(text.data(), text.data() + 16) + std::filesystem::path(MatchExtension(map)).wstring());
    }
    ~MatchFile() {
        Release();
        std::error_code error;
        std::filesystem::remove(path_, error);
    }
    MatchFile(const MatchFile&) = delete;
    MatchFile& operator=(const MatchFile&) = delete;
    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }
    // 从这时起别人删不掉它，也不能给它改名；finished：也不能再改内容。
    void Hold(bool finished) {
        Release();
        held_ = CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | (finished ? 0 : FILE_SHARE_WRITE), nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

private:
    void Release() { if (held_ != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(held_, INVALID_HANDLE_VALUE)); }
    std::filesystem::path path_;
    HANDLE held_ = INVALID_HANDLE_VALUE;
};

struct MatchIntake::Part {
    Part(const std::filesystem::path& folder, const MapFile& map) : file(folder, map) {}
    MatchFile file;
    std::optional<FileAssembly> assembly;
    std::uint64_t missing = 0;
    [[nodiscard]] QString Name() const { return QString::fromStdWString(file.Path().wstring()); }
};

MatchIntake::~MatchIntake() { Stop(); }

template <class Work> void MatchIntake::Run(Work work, void (MatchIntake::*done)(Made)) {
    stop_ = std::make_shared<std::atomic_bool>(false);
    life_.Run(this, [stop = stop_, work = std::move(work)](const KeepGoing& alive) { return work([&] { return !*stop && alive(); }); },
        [this, stop = stop_, done](std::shared_ptr<Made> made) { if (!*stop) (this->*done)(std::move(*made)); });
}

void MatchIntake::Start(const MapFile& map, Place place, std::optional<FileSignature> signature) {
    if (step_ != Step::Idle && SameFile(map_, map)) { Again(); return; }
    Stop();
    map_ = map;
    if (here_ && SameFile(hereMap_, map)) { emit Here(here_->Name()); return; }
    here_.reset();
    place_ = std::move(place);
    percent_ = -1;
    step_ = Step::Asking;
    if (signature) Describe(std::move(signature)); else emit Unknown();
}

void MatchIntake::Describe(std::optional<FileSignature> signature) {
    if (step_ != Step::Asking) return;
    // 答应的是哪一份就只收哪一份，别的一个字节也不下。
    if (!signature || signature->sha256 != map_.sha256 || signature->size != map_.size || signature->blockSize != kFileBlockBytes) Fail("房主那边的地图不是说好的那一份");
    else Build(std::move(*signature));
}

void MatchIntake::Build(FileSignature signature) {
    step_ = Step::Building;
    Run([part = std::make_shared<Part>(place_.folder, map_), signature = std::move(signature), like = place_.like](const KeepGoing& keepGoing) {
        auto started = FileAssembly::Start(part->file.Path(), signature, like, keepGoing);
        if (!started.Succeeded()) return Made{nullptr, Reason(started.diagnostics)};
        part->assembly = std::move(*started.value);
        part->missing = part->assembly->MissingBytes();
        part->file.Hold(false);
        return Made{part, {}};
    }, &MatchIntake::Built);
}
void MatchIntake::Built(Made made) {
    if (!made.part) { Fail(made.failed); return; }
    part_ = std::move(made.part);
    step_ = Step::Receiving;
    Report();
    if (part_->missing) emit Missing(part_->assembly->Missing()); else Check();
}

void MatchIntake::Write(const std::string& sha256, std::uint32_t block, std::string_view bytes) {
    if (step_ != Step::Receiving || sha256 != map_.sha256) return;
    const auto& have = part_->assembly->Have();
    const bool had = block < have.size() && have[block];
    if (const auto written = part_->assembly->Write(block, bytes); !written.Succeeded()) { Fail(Reason(written.diagnostics)); return; }
    if (!had) part_->missing -= bytes.size();
    Report();
    if (!part_->missing) Check();
}

void MatchIntake::Check() { // 几百 MB 的要核对一两秒
    step_ = Step::Checking;
    Run([part = std::exchange(part_, nullptr)](const KeepGoing&) {
        part->file.Hold(true);
        const auto finished = part->assembly->Finish();
        return finished.Succeeded() ? Made{part, {}} : Made{nullptr, Reason(finished.diagnostics)};
    }, &MatchIntake::Checked);
}
void MatchIntake::Checked(Made made) {
    if (!made.part) { Fail(made.failed); return; }
    step_ = Step::Idle;
    here_ = std::move(made.part);
    hereMap_ = map_;
    emit Here(here_->Name());
}

void MatchIntake::Report() {
    const int percent = static_cast<int>((map_.size - part_->missing) * 100 / map_.size);
    if (std::exchange(percent_, percent) != percent) emit Progress(percent);
}
void MatchIntake::Again() {
    if (step_ == Step::Asking) emit Unknown();
    else if (step_ == Step::Receiving) emit Missing(part_->assembly->Missing());
}
void MatchIntake::Stop() {
    if (stop_) *stop_ = true;
    step_ = Step::Idle;
    part_.reset();
}
void MatchIntake::Fail(const std::string& reason) {
    Stop();
    emit Failed(QString::fromStdString(reason));
}

void SweepMatchFiles(const std::filesystem::path& library) {
    std::error_code error;
    const auto each = [&](const std::filesystem::path& folder, const auto& visit) {
        for (std::filesystem::directory_iterator one(folder, error), end; !error && one != end; one.increment(error)) visit(one->path());
        error.clear();
    };
    std::vector<std::filesystem::path> maps;
    each(library, [&](const auto& path) { maps.push_back(path); });
    // 刚写过的可能是另一个编辑器正要收的，还没来得及占住。
    const auto recent = std::filesystem::file_time_type::clock::now() - std::chrono::seconds(10);
    for (const auto& map : maps) each(map / L"team", [&](const auto& path) {
        std::error_code failed;
        if (path.filename().wstring().starts_with(kPrefix) && std::filesystem::last_write_time(path, failed) < recent && !failed) std::filesystem::remove(path, failed);
    });
}

} // namespace War3Map::QtCollab
