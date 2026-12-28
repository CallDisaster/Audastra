#include "War3MapCore/Collab/RoomMatch.h"

#include "War3MapCore/Text/TextUtil.h"

#include <array>
#include <cstdio>

namespace War3Map::Collab {
namespace {
constexpr std::uint64_t kLargestMap = 1024ull * 1024 * 1024;
constexpr std::size_t kMaximumExtras = 128; // KKWE 有二三十个

[[nodiscard]] bool PlainText(std::string_view text, std::size_t limit) {
    return text.size() <= limit && std::ranges::none_of(text, [](char one) { return static_cast<unsigned char>(one) < 0x20; });
}
[[nodiscard]] std::string WithoutFolders(std::string_view text) {
    const auto letter = [](char one) { return (one >= 'a' && one <= 'z') || (one >= 'A' && one <= 'Z'); };
    const auto slash = [](char one) { return one == '\\' || one == '/'; };
    std::string kept;
    for (std::size_t at = 0; at < text.size();) {
        const auto rest = text.substr(at);
        const bool drive = rest.size() > 2 && letter(rest[0]) && rest[1] == ':' && slash(rest[2]) && (!at || !letter(text[at - 1]));
        const bool share = rest.size() > 2 && rest[0] == '\\' && rest[1] == '\\' && !slash(rest[2]);
        if (!drive && !share) { kept += text[at++]; continue; }
        std::size_t name = drive ? 3 : 2;
        for (auto next = name; next < rest.size() && static_cast<unsigned char>(rest[next]) >= 0x20 && std::string_view(":*?\"<>|").find(rest[next]) == std::string_view::npos; ++next)
            if (slash(rest[next])) name = next + 1;
        at += name;
    }
    return kept;
}
} // namespace

std::string VersionWithAbilities(std::string_view version) {
    std::string text(version);
    text.append("+").append(kMatchAbility).append(".").append(kNamesAbility).append(".").append(kHeardAbility).append(".").append(kCheckAbility);
    return text;
}

bool HasAbility(std::string_view version, std::string_view ability) {
    const auto plus = version.find('+');
    if (plus == version.npos) return false;
    auto rest = version.substr(plus + 1);
    while (true) {
        const auto dot = rest.find('.');
        if (rest.substr(0, dot) == ability) return true;
        if (dot == rest.npos) return false;
        rest.remove_prefix(dot + 1);
    }
}

std::string MatchExtension(const MapFile& map) {
    if (map.name.size() < 5) return {};
    auto extension = map.name.substr(map.name.size() - 4);
    for (auto& one : extension) if (one >= 'A' && one <= 'Z') one = static_cast<char>(one - 'A' + 'a');
    return extension;
}

bool MatchTerms::Reasonable() const {
    const auto extension = MatchExtension(map);
    if (!PlainText(map.name, 255) || map.name.find_first_of("/\\:") != map.name.npos || (extension != ".w3x" && extension != ".w3m")) return false;
    if (!map.size || map.size > kLargestMap || map.sha256.size() != 64
        || !std::ranges::all_of(map.sha256, [](char one) { return (one >= '0' && one <= '9') || (one >= 'a' && one <= 'f'); })) return false;
    if (!PlainText(game.version, 32) || game.tables.size() > 256 || lua > Lua::Whole) return false;
    if (extras.engine > Services::MapTestExtras::Engine::Kkwe || extras.files.size() > kMaximumExtras || programs.size() > Match::kMaximumPrograms
        || !std::ranges::all_of(programs, [](const auto& name) { return !name.empty() && PlainText(name, Match::kMaximumProgramName); })
        || !std::ranges::all_of(extras.files, [](const auto& file) { return !file.name.empty() && PlainText(file.name, 128); })) return false;
    const auto& seats = table.seats;
    if (seats.empty() || seats.size() > Match::kMaximumSeats || (table.layout != 0 && table.layout != 1 && table.layout != 3)) return false;
    if (!table.width || !table.height || table.width > 1024 || table.height > 1024) return false;
    unsigned colours = 0, taken = 0;
    for (const auto& seat : seats) {
        const auto race = seat.race & ~0x40;
        if (seat.colour >= Match::kMaximumSeats || seat.team >= Match::kMaximumSeats || (race != 1 && race != 2 && race != 4 && race != 8 && race != 0x20) || seat.skill > 2) return false;
        if (std::exchange(colours, colours | 1u << seat.colour) & 1u << seat.colour) return false;
    }
    if (players.empty() || players.size() > seats.size()) return false;
    for (std::size_t i = 0; i < players.size(); ++i) {
        const auto& player = players[i];
        if (!player.member || player.seat >= seats.size() || seats[player.seat].computer || player.state > MatchPlayer::State::Missed || player.percent > 100
            || !PlainText(player.note, MatchPlayer::kMaximumNote)) return false;
        if (std::exchange(taken, taken | 1u << player.seat) & 1u << player.seat) return false;
        for (std::size_t other = 0; other < i; ++other) if (players[other].member == player.member) return false;
    }
    return true;
}

bool OfferMatchMessage::Reasonable() const { return terms.Reasonable() && blockSize == kFileBlockBytes && FileSignature::DecodeBlocks(signature, terms.map.size, blockSize).has_value(); }

bool MatchTerms::SameMatch(const MatchTerms& other) const {
    const auto agreed = [](OfferMatchMessage message) {
        for (auto& player : message.terms.players) player = {player.member, player.seat};
        return PackMessage(message);
    };
    return agreed({*this, 0, {}}) == agreed({other, 0, {}});
}

std::string MatchNote(std::string_view text) { return Text::OneLine(WithoutFolders(text), MatchPlayer::kMaximumNote); }

std::string MatchFolder(const RoomMatch& match, std::uint32_t member) {
    const auto place = std::ranges::find(match.players, member, &MatchPlayer::member) - match.players.begin();
    std::array<char, 17> text{};
    std::snprintf(text.data(), text.size(), "%015llx%x", static_cast<unsigned long long>(match.id >> 4), static_cast<unsigned>(place));
    return text.data();
}
std::string MatchGamePath(const RoomMatch& match, std::uint32_t member) { return "Maps\\Audastra\\" + MatchFolder(match, member) + "\\test" + MatchExtension(match.map); }

std::string MatchAnnouncement(const RoomMatch& match, std::uint32_t member, std::uint32_t key, std::uint16_t port) {
    Match::GameHost::Setup setup;
    setup.mapPath = MatchGamePath(match, member);
    setup.version = Match::LanVersion(match.game.version);
    setup.check = match.check;
    setup.table = match.table;
    setup.key = key;
    return Match::Announcement(setup, 0, port);
}

} // namespace War3Map::Collab
