// 游戏自己的读法：数字、说明文件里的一行、表格里原地改一格。样例都是原创的，期望值按 1.27a 的算法另外算出来。
#include "../../src/ObjectData/GameNumbers.h"
#include "../../src/ObjectData/QuotedNumbers.h"
#include "../../src/ObjectData/SlkTableText.h"

#include <bit>
#include <cmath>
#include <iostream>

namespace {
using namespace War3Map::ObjectData;
using namespace War3Map::ObjectData::SlkText;

int failures = 0;
void Check(bool condition, std::string_view label) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << label << '\n'; }
}
std::uint32_t Bits(float value) { return std::bit_cast<std::uint32_t>(value); }

struct RealCase { const char* text; std::uint32_t bits; };
constexpr RealCase kReals[]{
    {"0", 0x00000000u}, {"1", 0x3F800000u}, {"-1", 0xBF800000u}, {"1.0", 0x3F800000u}, {"-1.0", 0xBF800000u}, {"10.00", 0x41200000u},
    {"100.0", 0x42C80001u}, {"480.6", 0x43F04CCEu}, {"480.60", 0x43F04CCDu}, {"711.58844", 0x4431E5AAu}, {"13.2", 0x41533334u},
    {"3.59999990", 0x40666666u}, {"0.02", 0x3CA3D70Bu}, {".5", 0x3F000000u}, {"-.5", 0xBF000000u}, {"0.0001", 0x38D1B718u},
    {"123456789", 0x4CEB79A2u}, {"1234567890", 0x4E932C05u}, {"12345678901", 0x5037F706u}, {"0.30000001192", 0x3E99999Au},
    {"1.23456789012", 0x3F9E0652u}, {"1e+09", 0x3F800000u}, {"1.5e3", 0x3FC00001u}, {"999999999.9", 0x4E6E6B27u}, {"0.000000001", 0x30897060u},
    {"00012.50", 0x41480000u}, {"-0", 0x00000000u}, {"-0.0", 0x00000000u}, {"+5.5", 0x40B00001u}, {"12.34.56", 0x414570A4u}, {"7 8", 0x40E00000u},
    {"5;6", 0x40A00000u}, {"2147483647.0", 0x4EFFFFFFu}, {"-285.7227", 0xC38EDC81u}, {"2141.178038", 0x4505D2DAu}, {"-206.0996", 0xC34E1980u},
    {"2130.3", 0x450524CDu}, {"-1892.0379", 0xC4EC8136u}, {"-145.4206", 0xC3116BACu}, {"1758.0", 0x44DBC001u}, {"-320.4", 0xC3A03334u},
    {"-2455.976775", 0xC5197FA1u}, {"2342.28295", 0x45126488u}, {"-2748.718", 0xC52BCB7Du}, {"2788.54669", 0x452E48C0u}, {"1433.49528", 0x44B32FDAu},
    {"-2055.0", 0xC5007000u}, {"1990.0", 0x44F8C001u}, {"-2642.7", 0xC5252B34u}, {"2277.3898", 0x450E563Du}, {"-2819.504", 0xC5303810u},
    {"-1042.2399", 0xC48247ADu}, {"2054.5628", 0x45006901u}, {"-1598.13", 0xC4C7C429u}, {"-1.36109", 0xBFAE3834u}, {"-2490.06743", 0xC51BA115u},
    {"-1331.0226", 0xC4A660B9u}, {"2974.14985", 0x4539E267u}, {"-2500.78", 0xC51C4C7Bu}, {"-1108.3", 0xC48A899Au}, {"77.0", 0x429A0000u},
    {"-2578.659003", 0xC5212A8Cu}, {"-2352.0", 0xC5130000u}, {"2079.502", 0x4501F808u}, {"-2599.0", 0xC5227000u}, {"2084.0", 0x45024000u},
    {"-1719.0", 0xC4D6E001u}, {"-180.07634", 0xC334138Cu}, {"-615.0", 0xC419C000u}, {"397.5", 0x43C6C001u}, {"1671.07", 0x44D0E23Eu},
    {"-978.64", 0xC474A8F6u}, {"-1004.486", 0xC47B1F1Bu}, {"1548.0", 0x44C18001u}, {"-2192.42119", 0xC50906BEu}, {"-2394.0", 0xC515A000u},
    {"-210.361", 0xC3525C6Bu}, {"-1933.9312", 0xC4F1BDCDu}, {"-1869.6872", 0xC4E9B5FEu}, {"-1855.89351", 0xC4E7FC99u}, {"1617.132", 0x44CA2439u},
    {"862.0", 0x44578001u}, {"-630.9", 0xC41DB99Au}, {"-2997.174549", 0xC53B52CCu}, {"2825.574337", 0x45309931u}, {"556.0", 0x440B0000u},
    {"-1735.739", 0xC4D8F7A6u}, {"2975.0143", 0x4539F03Au}, {"851.0", 0x4454C001u}, {"-2747.4", 0xC52BB667u}, {"-1720.54", 0xC4D71148u},
    {"-2942.5486", 0xC537E8C7u}, {"-1026.27", 0xC48048A4u}, {"0.39", 0x3EC7AE15u}, {"0.0901", 0x3DB88659u}, {"0.015509", 0x3C7E1977u},
    {"0.37170405", 0x3EBE4FFEu}, {"0.12722109", 0x3E02463Fu}, {"0.832", 0x3F54FDF4u}, {"0.867", 0x3F5DF3B6u}, {"0.62724", 0x3F2092CEu},
    {"0.9084", 0x3F688CE7u}, {"0.725", 0x3F39999Au}, {"0.73942439", 0x3F3D4AEAu}, {"0.1965898", 0x3E494ED8u}, {"0.88", 0x3F6147AFu},
    {"0.42", 0x3ED70A3Eu}, {"0.109047264", 0x3DDF542Du}, {"0.9627", 0x3F767382u}, {"0.7398287", 0x3F3D656Bu}, {"0.2569814", 0x3E839312u},
    {"0.293", 0x3E960419u}, {"0.93", 0x3F6E147Bu}, {"0.12640017", 0x3E016F0Cu}, {"0.56", 0x3F0F5C29u}, {"0.2802", 0x3E8F7660u},
    {"0.75", 0x3F400000u}, {"0.26919393", 0x3E89D3C9u}, {"0.2", 0x3E4CCCCEu}, {"0.176254", 0x3E347BEFu}, {"0.531", 0x3F07EF9Eu},
    {"0.092", 0x3DBC6A7Fu}, {"0.89094", 0x3F6414A7u}
};

void NumbersAreReadLikeTheGame() {
    for (const auto& [text, bits] : kReals) {
        const auto value = GameNumbers::ReadReal(text);
        Check(value && Bits(*value) == bits, std::string("a real as the game reads it: ") + text);
    }
    // 小数位多到算不准的，不猜。
    Check(!GameNumbers::ReadReal("0.00000000000000012"), "too many decimals to be sure");
    Check(GameNumbers::ReadInteger("12") == 12 && GameNumbers::ReadInteger("-3") == -3 && GameNumbers::ReadInteger("0x1F") == 31
        && GameNumbers::ReadInteger("010") == 8 && GameNumbers::ReadInteger("'A000'") == 0x41303030 && GameNumbers::ReadInteger("x") == 0, "integers in a text file");
    const auto kind = [](std::string_view text) { return GameNumbers::ReadCell(text).kind; };
    using enum GameNumbers::Cell::Kind;
    Check(kind("") == Empty && kind("12") == Integer && kind("-12") == Integer && kind("1.5") == Real && kind(".5") == Real && kind("1e9") == Real
        && kind("0abc") == Integer && kind("0abd") == Real && kind("-") == Integer && kind("_") == Text && kind("A000") == Text, "what a cell of a table counts as");
    // 这就是以前十亿变成一的原因。
    Check(Bits(*GameNumbers::CellReal(GameNumbers::ReadCell("1e+09"))) == Bits(1.0f), "an exponent is not read");
    Check(GameNumbers::CellInteger(GameNumbers::ReadCell("2.9")) == 2 && GameNumbers::CellInteger(GameNumbers::ReadCell("abc")) == 0, "a cell read as an integer");
    Check(Bits(GameNumbers::FromInteger(16777217)) == Bits(16777216.0f) && GameNumbers::FromInteger(-5) == -5.0f && GameNumbers::FromInteger(0) == 0.0f, "integer to real cuts bits off");
}

// 说明文字里引用的数，照游戏显示的样子写成数字。
void QuotedNumbersAreShownLikeTheGame() {
    using namespace GameRead;
    const QuotedNumber number = [](const std::string& id, const std::string& column) -> std::optional<float> {
        if (id != "A001") return std::nullopt;
        if (column == "DataA1") return 12.75f;
        if (column == "DataB1") return 0.15f;
        if (column == "DataC1") return -0.04f;
        if (column == "DataD1") return 0.25f;
        return column == "Dur1" ? 3e9f : 0.0f;
    };
    const auto shows = [&](std::string_view text, std::string_view expected) {
        const auto written = WithNumbers(text, number);
        Check(written == expected, "\"" + std::string(text) + "\" is shown as \"" + written + "\"");
    };
    shows("Deals <A001,DataA1> damage, <A001,DataB1,%>% of the time.", "Deals 12 damage, 15% of the time.");
    shows("<A001,DataA1,.> and <A001,DataA1> and <A001,Area1>", "12.8 and 12.8 and 0"); // 小数点记号管到后面的
    shows("<A001,DataD1,.> <A001,DataC1> <A001,DataC1,+>", "0.3 -0.0 0.0");
    shows("<A001,DataA1> of <h001,HP>", "12 of <h001,HP>");
    shows("<h001,HP> of <A001,DataA1,.>", "<h001,HP> of 12.8");
    shows("<h001,HP,.> of <A001,DataA1>", "<h001,HP,.> of 12.8");
    // 换掉前面的，留下的那一处就不写小数了；写得不规整的，游戏会吃掉一段；太大的写不出一样的。
    for (const auto* text : {"<A001,DataA1,.> of <h001,HP>", "<b>Hits</b> for <A001,DataA1>", "<A001,DataA1", "<A001,DataA1,.%>", "a < b, <A001,DataA1>", "<A001,Dur1>", "No numbers."})
        shows(text, text);
    Check(ShowsNumbers(ObjectType::Item, "ubertip") && !ShowsNumbers(ObjectType::Item, "tip") && !ShowsNumbers(ObjectType::Unit, "unubertip")
        && ShowsNumbers(ObjectType::Ability, "unubertip") && ShowsNumbers(ObjectType::Upgrade, "researchubertip") && !ShowsNumbers(ObjectType::Buff, "buffubertip"), "the texts the game puts numbers into");
}

void WrittenNumbersReadBackExactly() {
    const auto exact = [](float value) {
        const auto text = GameNumbers::RealText(value);
        return text && Bits(*GameNumbers::ReadReal(*text)) == Bits(value) && Bits(*GameNumbers::CellReal(GameNumbers::ReadCell(*text))) == Bits(value);
    };
    for (const float value : {0.35f, 1.5f, 480.6f, 711.58844f, 13.2f, 3.6f, 0.02f, -0.75f, 1.23456789f, 1e9f, -2147483520.0f, 0.1f, 1.0f / 3.0f})
        Check(exact(value), "a value written so that the game reads the same: " + std::to_string(value));
    Check(GameNumbers::RealText(1e9f) == "1000000000" && GameNumbers::RealText(900.0f) == "900" && GameNumbers::RealText(0.0f) == "0"
        && GameNumbers::RealText(-0.0f) == "0" && GameNumbers::RealText(-15.0f) == "-15", "whole numbers stay whole");
    // 作者平时填的两位小数，六百个里只有一个写不出来；写不出来的，附近每一种写法都确实读不回它。
    int missing = 0;
    for (int hundredths = 1; hundredths <= 20000; ++hundredths) {
        const auto value = static_cast<float>(hundredths / 100.0);
        if (exact(value)) continue;
        ++missing;
        for (int decimals = 0; decimals < 16; ++decimals) {
            const auto middle = std::floor(static_cast<double>(value) * std::pow(10.0, decimals));
            for (double digits = std::max(0.0, middle - 200); digits <= middle + 200 && digits < 1e9; ++digits) {
                auto text = std::to_string(static_cast<long long>(digits));
                if (decimals > 0) {
                    if (static_cast<int>(text.size()) <= decimals) text.insert(0, decimals + 1 - text.size(), '0');
                    text.insert(text.size() - decimals, 1, '.');
                }
                const auto read = GameNumbers::ReadReal(text);
                Check(!read || Bits(*read) != Bits(value), "a text that was not found: " + text);
            }
        }
    }
    Check(missing <= 32, "values with two decimals up to 200 that cannot be written: " + std::to_string(missing));
    Check(!GameNumbers::RealText(std::nanf("")) && !GameNumbers::RealText(INFINITY), "no text for something that is no number");
}

void ListsAreSplitLikeTheGame() {
    using Items = std::vector<std::string>;
    Check(SplitGameItems("").empty() && SplitGameItems("\"\"") == Items{""} && SplitGameItems("a,,b") == Items{"a", "", "b"} && SplitGameItems("a,") == Items{"a"}
        && SplitGameItems(",a") == Items{"", "a"} && SplitGameItems("\"a, b\",c") == Items{"a, b", "c"} && SplitGameItems("\"a\"") == Items{"a"}
        && SplitGameItems("\"open, end") == Items{"open, end"} && SplitGameItems(" a , b ") == Items{" a ", " b "} && SplitGameItems("a\"b,c") == Items{"a\"b", "c"}
        && SplitGameItems("\"\",\"\"") == Items{"", ""}, "items of a line in a text file");
    for (const std::string text : {"", "plain", " edges ", "a, b", "say \"hi\"", "|cffff0000red|r", "a,"}) {
        const auto token = GameItemToken(text);
        Check(token && SplitGameItems(*token) == Items{text} && SplitGameItems(*token + "," + *token) == Items{text, text}, "one item written and read back: " + text);
    }
    Check(!GameItemToken("two\nlines") && !GameItemToken("\"first") && !GameItemToken("a \"b\", c"), "items that cannot be written");
}

void TablesAreChangedInPlace() {
    const std::string source = "ID;PWXL;N;E\r\nB;X3;Y4;D0\r\nC;X1;Y1;K\"id\"\r\nC;X2;K\"name\"\r\nC;X3;K\"value\"\r\nF;W1 1 10\r\n"
        "C;X1;Y2;K\"aaaa\"\r\nC;X2;K\"one; two\"\r\nC;X3;K5\r\nC;Y3;X1;K\"bbbb\"\r\nC;X3;K6\r\nC;X1;Y4;K\"cccc\"\r\nE\r\n";
    const auto table = ParseRawSlk(source);
    Check(table.Succeeded() && table.value->rows.at("bbbb") == 3 && table.value->columns.at("value") == 3, "a small table");
    if (!table.Succeeded()) return;
    const auto same = RewriteSlk(*table.value, {}, {});
    Check(same.Succeeded() && *same.value == source, "nothing to change keeps every byte");
    const auto changed = RewriteSlk(*table.value, {{2, {{2, "\"new\""}, {3, "7"}}}, {3, {{2, "\"added\""}, {3, {}}}}}, {{{1, "\"dddd\""}, {3, "9"}}});
    Check(changed.Succeeded() && *changed.value == "ID;PWXL;N;E\r\nB;X3;Y5;D0\r\nC;X1;Y1;K\"id\"\r\nC;X2;K\"name\"\r\nC;X3;K\"value\"\r\nF;W1 1 10\r\n"
        "C;X1;Y2;K\"aaaa\"\r\nC;X2;K\"new\"\r\nC;X3;K7\r\nC;Y3;X1;K\"bbbb\"\r\nC;X3;K\r\nC;X1;Y4;K\"cccc\"\r\n"
        "C;X2;Y3;K\"added\"\r\nC;X1;Y5;K\"dddd\"\r\nC;X3;Y5;K9\r\nE\r\n", "cells replaced where they are, new ones at the end");
    const auto again = changed.Succeeded() ? ParseRawSlk(*changed.value) : ParseRawSlk({});
    Check(again.Succeeded() && again.value->cells.at(2).at(3) == "7" && DecodeToken(again.value->cells.at(3).at(3)).empty() && again.value->rows.at("dddd") == 5, "the changed table reads back");
}

void TextFilesAreChangedInPlace() {
    const std::string source = "\xEF\xBB\xBF// notes\r\n[hfoo]\r\nName=Footman\r\n Name=with a space\r\nUbertip=\"a, b\"\r\n[broken\r\nTip=still hfoo\r\n\r\n[HFOO] more\r\nName=again";
    const auto file = ParseRawProfile(source);
    Check(file.sections.size() == 2 && file.sectionsByLowerId.at("hfoo").size() == 2 && file.sections[0].entries.size() == 4 && file.sections[0].entries[1].key == " Name"
        && file.sections[0].entries[3].key == "Tip" && file.sections[1].entries[0].value == "again", "sections, keys with their spaces, a line without a closing bracket");
    Check(RewriteProfile(file, {}, {}) == source, "nothing to change keeps every byte");
    const auto text = RewriteProfile(file, {{file.sections[0].entries[0].begin, "Name=Guard"}, {file.sections[1].entries[0].begin, {}}}, {{"h001", {{"Name", "\"One, two\""}}}});
    Check(text == "\xEF\xBB\xBF// notes\r\n[hfoo]\r\nName=Guard\r\n Name=with a space\r\nUbertip=\"a, b\"\r\n[broken\r\nTip=still hfoo\r\n\r\n[HFOO] more\r\n\r\n[h001]\r\nName=\"One, two\"\r\n",
        "one line replaced, one removed, a section added");
}

} // namespace

int main() {
    NumbersAreReadLikeTheGame();
    WrittenNumbersReadBackExactly();
    QuotedNumbersAreShownLikeTheGame();
    ListsAreSplitLikeTheGame();
    TablesAreChangedInPlace();
    TextFilesAreChangedInPlace();
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "game_reading=1\n";
    return 0;
}
