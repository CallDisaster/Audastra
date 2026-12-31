#include "../../src/ScriptBuild/GameScreenshot.h"
#include <windows.h>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
void Need(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
void Tga(const std::filesystem::path& path, bool pixels = true, char width = 1) {
    std::array<char,26> data{}; data[2]=2; data[12]=width; data[14]=1; data[16]=32;
    std::ofstream file(path, std::ios::binary); file.write(data.data(), pixels ? 18 + 4 * width : 18);
}
}
int main() {
    using namespace War3Map;
    auto root=std::filesystem::temp_directory_path() / (L"audastra-shot-files-" + std::to_wstring(GetCurrentProcessId()));
    try {
        using namespace Script::detail;
        const std::array own{ScreenshotWriter{42,false,false}};
        Need(OtherScreenshotWriters(42,true,own).value == std::optional{false}, "original verified handle remains authoritative when reopen denied");
        const std::array foreign{ScreenshotWriter{42,false,false},ScreenshotWriter{43,false,false}};
        Need(OtherScreenshotWriters(42,true,foreign).value == std::optional{true}, "a game nobody can ask about counts as one of this folder");
        const std::array another{ScreenshotWriter{42,false,false},ScreenshotWriter{43,true,true}};
        Need(OtherScreenshotWriters(42,true,another).value == std::optional{true}, "a second game of the same folder is noticed");
        const std::array different{ScreenshotWriter{42,false,false},ScreenshotWriter{43,true,false}};
        Need(OtherScreenshotWriters(42,true,different).value == std::optional{false} && OtherScreenshotWriters(42,false,own).value == std::optional{true}
            && !OtherScreenshotWriters(99,true,own).Succeeded(), "other-directory game is independent; partial enumeration counts as shared; absent original rejected");
        const auto sent=[](bool shared=false){return Result<ScreenshotSent>::Success({1,1,shared});};
        std::filesystem::remove_all(root); // 上一次没过时会留下，进程号又会重复用
        Need(std::filesystem::create_directory(root), "fresh screenshot fixture");
        Tga(root / "old.tga");
        auto none=CollectNativeGameScreenshot(root,25,[&]{return sent();});
        Need(!none.Succeeded(), "old screenshot cannot satisfy a new request");
        auto failed=CollectNativeGameScreenshot(root,25,[]{return Result<ScreenshotSent>::Failure("Fixture","input-failed","not sent");});
        Need(!failed.Succeeded() && failed.diagnostics.front().code=="input-failed", "input failure stays failure");
        auto shot=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "new.tga");return sent();});
        Need(shot.Succeeded() && shot.value->filename()=="new.tga", "only newly completed image returned");
        auto partial=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "partial.tga",false);return sent();});
        Need(!partial.Succeeded(), "header without pixels is not a frame");
        auto multiple=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "one.tga");Tga(root / "two.tga");return sent();});
        Need(!multiple.Succeeded() && multiple.diagnostics.front().code=="MAP_TEST_SCREENSHOT_AMBIGUOUS", "multiple new frames cannot be attributed uniquely");
        // 作者自己的魔兽也在往这个文件夹存图：大小不一样的不是我们的，一样大的有两张就都不要，都留在原地
        auto foreignOnly=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "wide.tga",true,2);return sent(true);});
        Need(!foreignOnly.Succeeded() && foreignOnly.diagnostics.front().code=="MAP_TEST_SCREENSHOT_TIMEOUT", "a picture of another size belongs to the other game");
        auto ours=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "wide2.tga",true,2);Tga(root / "ours.tga");return sent(true);});
        Need(ours.Succeeded() && ours.value->filename()=="ours.tga", "ours is told apart by its size");
        auto twins=CollectNativeGameScreenshot(root,25,[&]{Tga(root / "ours2.tga");Tga(root / "theirs2.tga");return sent(true);});
        Need(!twins.Succeeded() && twins.diagnostics.front().code=="MAP_TEST_SCREENSHOT_AMBIGUOUS" && std::filesystem::exists(root / "theirs2.tga"), "two of our size are left alone");
        // 时限快到时才写出来的，看见了就等它稳下来
        std::jthread later;
        auto late=CollectNativeGameScreenshot(root,1000,[&]{later=std::jthread([&]{Sleep(1150);Tga(root / "late.tga");});return sent(true);});
        later.join();
        Need(late.Succeeded() && late.value->filename()=="late.tga", "a picture written shortly before the deadline is not lost");
        std::filesystem::remove_all(root);
        std::cout<<"Native screenshot collection fixtures passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
