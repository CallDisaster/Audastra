#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/IO/SharedFile.h"
#include "War3MapCore/ProjectSaveControl.h"
#include "War3MapCore/Text/TextFile.h"
#include "War3MapCore/Text/TextUtil.h"

#include <Windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

class ScratchDirectory {
public:
    ScratchDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() / ("forge-core-text-io-" + std::to_string(stamp));
        if (!std::filesystem::create_directory(path_)) throw std::runtime_error("scratch directory collision");
    }
    ~ScratchDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    const std::filesystem::path& Path() const { return path_; }
private:
    std::filesystem::path path_;
};

void TestText() {
    using namespace War3Map::Text;
    Require(TrimHorizontal(" \tA\r\n ") == "A\r\n", "horizontal trim preserves CR/LF");
    Require(TrimLineWhitespace(" \t\r\nA\r\n ") == "A", "line trim removes four explicit characters");
    Require(TrimLineWhitespace("\vA\f") == "\vA\f", "line trim preserves VT/FF");
    Require(TrimLineWhitespaceCopy(" \t\r\nA\r\n ") == "A", "line trim copy owns its result");
    Require(TrimCWhitespace("\vA\f") == "A", "C whitespace includes VT/FF");
    Require(TrimCWhitespaceCopy("\vA\f") == "A", "copy trim owns its result");
    Require(TrimAsciiControlSpaceCopy(std::string_view("\0\x1f" "A\x1f", 4)) == "A",
        "control-space trim includes NUL and unit separator");
    Require(TrimLineWhitespace(" \t\r\n").empty(), "all whitespace yields empty view");
    Require(LowerAscii("AZaz09_\xC3\x84") == "azaz09_\xC3\x84", "ASCII lower leaves UTF-8 unchanged");
    Require(UpperAscii("AZaz09_\xC3\xA4") == "AZAZ09_\xC3\xA4", "ASCII upper leaves UTF-8 unchanged");
    Require(LowerCType("A_Z") == "a_z" && UpperCType("a_z") == "A_Z",
        "C locale byte casing retains existing ASCII spellings");
    const auto fields = SplitPlain(",a,,", ',');
    Require(fields.size() == 4 && fields[0].empty() && fields[1] == "a"
        && fields[2].empty() && fields[3].empty(), "plain split keeps empty fields");
    Require(SplitPlain("", ',').size() == 1, "empty text has one empty field");
    Require(ListNames({"a", "b"}) == "a、b" && ListNames({"a", "b", "c"}, 2) == "a、b 等 3 个" && ListNames({}).empty(), "names in one line");
    Require(HeadUtf8("ab", 2) == "ab" && HeadUtf8("地图", 6) == "地图" && HeadUtf8("地图", 5) == "地" && HeadUtf8("地图", 2).empty() && HeadUtf8("abc", 0).empty(),
        "no character is cut in two");
    Require(OneLine("第一行\r\n\t第二行", 64) == "第一行   第二行" && OneLine("地图\n", 4) == "地", "one line for people to read");
    const std::string_view mixed = "a\r\nb\rc\n\nd";
    std::string shown;
    for (const auto& line : LineSpans(mixed))
        shown.append(mixed.substr(line.begin, line.end - line.begin)).append("|").append(std::to_string(line.next - line.end)).append(";");
    Require(shown == "a|2;b|1;c|1;|1;d|0;", "every kind of line break is recognised");
    Require(LineSpans("").empty() && LineSpans("\n").size() == 1 && LineSpans("a\r\n").size() == 1, "a final break adds no line");
}

void TestFileBytes() {
    using namespace War3Map::IO;
    ScratchDirectory scratch;
    const auto file = scratch.Path() / std::filesystem::path(u8"样例.bin");
    const std::array bytes{std::byte{0}, std::byte{0xff}, std::byte{0x41}, std::byte{0}};
    Require(WriteFileBytes(file, bytes).Succeeded(), "binary write");
    const auto read = ReadFileBytes(file, bytes.size());
    Require(read.Succeeded() && *read.value == std::vector<std::byte>(bytes.begin(), bytes.end()),
        "binary roundtrip including NUL");
    const auto capped = ReadFileBytes(file, bytes.size() - 1);
    Require(!capped.Succeeded() && capped.diagnostics[0].code == "FILE_SIZE_LIMIT"
        && capped.diagnostics[0].origin->source == file, "capacity diagnostic and path");
    Require(WriteFileBytes(file, {}).Succeeded(), "empty write");
    const auto empty = ReadFileBytes(file, 0);
    Require(empty.Succeeded() && empty.value->empty(), "empty roundtrip");
    const auto missing = ReadFileBytes(scratch.Path() / "missing");
    Require(!missing.Succeeded() && missing.diagnostics[0].origin.has_value(), "missing file diagnostic");
    Require(!ReadFileBytes(scratch.Path()).Succeeded(), "directory is not a file");
    Require(!WriteFileBytes(scratch.Path(), bytes).Succeeded(), "directory cannot be opened for writing");
    Require(PathUtf8(std::filesystem::path(u8"样例.bin")) == "\xE6\xA0\xB7\xE4\xBE\x8B.bin",
        "path UTF-8 encoding");
}

// 提示里的路径是 UTF-8：以前按系统编码写，中文成了乱码；系统编码里没有的字直接抛异常，连提示都出不来。
void TestPathsInMessages() {
    ScratchDirectory scratch;
    const auto missing = scratch.Path() / L"没有这个文件 \xD55C\xAE00 \xD83D\xDE00.bin";
    const auto hash = War3Map::Sha256File(missing);
    Require(!hash.Succeeded() && hash.diagnostics.size() == 1, "hash of a missing file succeeded");
    Require(hash.diagnostics.front().message.find(War3Map::IO::PathUtf8(missing)) != std::string::npos, "message does not carry the path as UTF-8");
    Require(War3Map::IO::SystemErrorText(std::error_code(5, std::system_category())) == "Windows 错误 5", "system error text is not plain");
}

void TestSharedFile() { // 开着的时候，别人照样能删、能换；这里读到的还是打开时的那一份
    using namespace War3Map::IO;
    ScratchDirectory scratch;
    const auto write = [&](const char* name, const char* text) {
        const auto path = scratch.Path() / name;
        Require(WriteFileBytes(path, std::as_bytes(std::span(std::string_view(text)))).Succeeded(), "write a small file");
        return path;
    };
    const auto read = [](const SharedFile& file, std::uint64_t from, std::size_t most) {
        std::string text(most, '?');
        text.resize(file.Read(from, text));
        return text;
    };
    const auto path = write("map", "0123456789");
    const SharedFile first(path);
    Require(first.IsOpen() && first.Size() == 10 && read(first, 0, 4) == "0123" && read(first, 7, 10) == "789" && read(first, 10, 5).empty() && read(first, 99, 5).empty(), "read from anywhere");
    Require(std::filesystem::remove(path) && !std::filesystem::exists(path), "somebody deletes it");
    (void)write("map", "another");
    Require(read(first, 0, 10) == "0123456789" && read(SharedFile(path), 0, 10) == "another", "the old one is still read");
    auto moved = SharedFile(path);
    const auto held = std::move(moved);
    Require(!moved.IsOpen() && read(moved, 0, 1).empty() && !moved.Size() && read(held, 0, 7) == "another", "handed on");
    const SharedFile none(scratch.Path() / "none"), folder(scratch.Path());
    Require(!none.IsOpen() && !none.Size() && read(none, 0, 1).empty() && !folder.IsOpen(), "nothing to read");
}

// 整份读进内存：不拦着别人写。读的当中有人在写就等它写完，读到的要么全是一个时候的，要么说读不成。
void TestWholeFile() {
    using namespace War3Map::IO;
    ScratchDirectory scratch;
    const auto path = scratch.Path() / "map";
    constexpr std::size_t kSize = 48u << 20, kPiece = 1u << 20;
    std::vector<std::byte> content(kSize, std::byte{1});
    Require(WriteFileBytes(path, content).Succeeded(), "write a large file");
    const auto open = [&](DWORD access) {
        const HANDLE handle = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        Require(handle != INVALID_HANDLE_VALUE, "open the large file");
        return std::unique_ptr<void, decltype(&CloseHandle)>(handle, &CloseHandle);
    };
    const auto reader = open(GENERIC_READ);
    const auto quiet = ReadWholeFile(reader.get(), kSize);
    Require(quiet.Succeeded() && *quiet.value->bytes == content && quiet.value->stamp == StampOf(reader.get()), "nobody writes");
    const auto large = ReadWholeFile(reader.get(), kSize - 1);
    Require(!large.Succeeded() && large.diagnostics.front().code == "FILE_TOO_LARGE", "the limit is kept");

    std::atomic<bool> started = false, stop = false;
    std::byte last{};
    const auto keepWriting = [&](std::chrono::milliseconds time) { // 一直从头到尾写同一个数，写完一遍换下一个
        const auto writer = open(GENERIC_WRITE);
        const auto until = std::chrono::steady_clock::now() + time;
        std::vector<std::byte> piece(kPiece);
        for (int round = 2; std::chrono::steady_clock::now() < until && !stop; ++round) {
            last = static_cast<std::byte>(round % 200 + 2);
            std::memset(piece.data(), std::to_integer<int>(last), piece.size());
            SetFilePointer(writer.get(), 0, nullptr, FILE_BEGIN);
            for (std::size_t at = 0; at < kSize; at += kPiece) {
                DWORD written = 0;
                (void)WriteFile(writer.get(), piece.data(), kPiece, &written, nullptr);
                started = true;
            }
        }
    };
    {
        std::jthread writer([&] { keepWriting(std::chrono::seconds(30)); });
        while (!started) std::this_thread::yield();
        const auto refused = ReadWholeFile(reader.get(), kSize, std::chrono::milliseconds(300));
        stop = true;
        Require(!refused.Succeeded() && refused.diagnostics.front().code == "FILE_BEING_WRITTEN", "it does not hand out a mixture");
    }
    started = stop = false;
    std::jthread writer([&] { keepWriting(std::chrono::milliseconds(500)); });
    while (!started) std::this_thread::yield();
    const auto waited = ReadWholeFile(reader.get(), kSize, std::chrono::seconds(20));
    writer.join();
    Require(waited.Succeeded() && *waited.value->bytes == std::vector<std::byte>(kSize, last), "it waits until the writer is done");
}

void TestTextFile() { // 作者电脑上的文本：几种常见的存法读出来都一样，不是文字的说清楚
    using War3Map::Text::DecodeTextFile;
    const auto read = [](std::string_view bytes, std::string_view text, std::string_view encoding, const char* reason) {
        const auto decoded = DecodeTextFile(bytes);
        Require(decoded.Succeeded() && decoded.value->text == text && decoded.value->encoding == encoding, reason);
    };
    const auto refused = [](std::string_view bytes, std::string_view code, const char* reason) {
        const auto decoded = DecodeTextFile(bytes);
        Require(!decoded.Succeeded() && decoded.diagnostics.front().code == code && !decoded.diagnostics.front().message.empty(), reason);
    };
    read("步兵\r\n骑士", "步兵\r\n骑士", "utf-8", "plain UTF-8, line ends untouched");
    read("\xEF\xBB\xBF步兵", "步兵", "utf-8-bom", "UTF-8 with a mark");
    read("\xB2\xBD\xB1\xF8\x80", "步兵€", "gbk", "GBK as Notepad writes it");
    read("\xB2\xBD\x82\x35\x8F\x33", "步\xE9\xBE\xA6", "gbk", "a four-byte GB18030 character");
    read(std::string_view("\xFF\xFE\x65\x6B\x75\x51", 6), "步兵", "utf-16le", "UTF-16 LE");
    read(std::string_view("\xFE\xFF\x6B\x65\x51\x75", 6), "步兵", "utf-16be", "UTF-16 BE");
    read(std::string_view("\xFF\xFE\x3D\xD8\x00\xDE", 6), "\xF0\x9F\x98\x80", "utf-16le", "a surrogate pair");
    read("", "", "utf-8", "an empty file");
    refused(std::string_view("PK\x03\x04\0\0", 6), "TEXT_NOT_TEXT", "a zip is no text");
    refused("\xFF\xFF", "TEXT_ENCODING_UNKNOWN", "no encoding fits");
    refused("\xEF\xBB\xBF\xFF", "TEXT_ENCODING_UNKNOWN", "a UTF-8 mark with something else behind it");
    refused(std::string_view("\xFF\xFE\x3D\xD8", 4), "TEXT_ENCODING_UNKNOWN", "half a surrogate pair");
    refused("\xFF\xFE\x65", "TEXT_ENCODING_UNKNOWN", "an odd number of bytes");
}

void TestHashingLetsOthersReplace() { // 算一张大地图的时候，别的编辑器照样能把它存成新的；算出来的是打开时那一份
    using namespace War3Map;
    ScratchDirectory scratch;
    const auto path = scratch.Path() / "map";
    const std::string old(3 * 1024 * 1024 + 5, 'a');
    Require(IO::WriteFileBytes(path, std::as_bytes(std::span(old))).Succeeded(), "write the old map");
    bool replaced = false;
    const ProjectSaveControl control([&](ProjectSaveStage, std::uint64_t) {
        if (replaced) return;
        std::error_code error;
        replaced = std::filesystem::remove(path, error)
            && IO::WriteFileBytes(path, std::as_bytes(std::span(std::string_view("new")))).Succeeded();
    });
    const auto during = Sha256File(path, &control), after = Sha256File(path);
    Require(replaced && during.Succeeded() && *during.value == *Sha256Text(old).value, "hashing kept others from replacing the file");
    Require(after.Succeeded() && *after.value == *Sha256Text("new").value, "the new file is hashed");
    Require(!Sha256File(scratch.Path()).Succeeded(), "a folder has no hash");
}
} // namespace

int main() {
    try {
        TestText();
        TestWholeFile();
        TestTextFile();
        TestFileBytes();
        TestPathsInMessages();
        TestSharedFile();
        TestHashingLetsOthersReplace();
        std::cout << "Core text and file byte tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
