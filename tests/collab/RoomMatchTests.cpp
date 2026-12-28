#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Collab/RoomHost.h"
#include "War3MapCore/Collab/SecureChannel.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>

// 房间里一起测试的规则：几个 RoomClient 和一个 RoomHost 用真的消息说话，主机由测试自己扮。
namespace {
using namespace War3Map;
using namespace War3Map::Collab;
using State = MatchPlayer::State;
using Stage = RoomMatch::Stage;
using Ending = RoomMatch::Ending;
using News = Match::GameHost::News;

void Require(bool value, const std::string& what) { if (!value) throw std::runtime_error(what); }
std::string ReadAll(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    std::stringstream text;
    text << input.rdbuf();
    return text.str();
}

struct Room {
    struct Seat {
        std::string name;
        RoomClient client;
        RoomHost::Connection connection = 0;
        std::string said;       // 主机对他的魔兽说过的，按收到的先后
        ByteStream words;       // 他的魔兽和主机之间
        bool greeted = false;   // 这一条连接上房主说过一起测试的事；在那以前不能说游戏的话
        std::uint32_t Id() const { return client.Room().member; }
        const RoomMatch& Match() const { return client.Matches().Current(); }
    };
    std::filesystem::path root;
    std::string map; // 测试地图的内容
    FileSignature signature;
    RoomHost host{"room", "test"};
    std::vector<std::unique_ptr<Seat>> seats; // 第一个是房主自己
    RoomHost::Connection next = 1;
    std::int64_t now = 1'000;
    std::vector<RoomMatchHost::Words> words; // 各人的魔兽说的
    std::size_t blocks = 0;

    explicit Room(std::size_t people, const std::string& name) : root(std::filesystem::temp_directory_path() / ("audastra-room-match-" + name)) {
        std::error_code error;
        std::filesystem::remove_all(root, error);
        std::filesystem::create_directories(root);
        std::mt19937_64 random(people);
        map.resize(5 * kFileBlockBytes + 77);
        for (auto& byte : map) byte = static_cast<char>(random());
        std::ofstream(root / "made.w3x", std::ios::binary) << map;
        signature = *SignFile(root / "made.w3x").value;
        host.Open({}, {}, {});
        for (std::size_t i = 0; i < people; ++i) {
            seats.push_back(std::make_unique<Seat>(Seat{"member " + std::to_string(i), RoomClient({"member " + std::to_string(i), {}}, "0.8.1")}));
            Connect(i);
        }
        Talk();
    }
    ~Room() { std::error_code error; std::filesystem::remove_all(root, error); }
    void Connect(std::size_t i) {
        auto& seat = *seats[i];
        seat.connection = next++;
        host.Connected(seat.connection, i == 0);
        seat.client.Connected();
    }
    void Cut(std::size_t i) { // 连接断了
        auto& seat = *seats[i];
        host.Disconnected(std::exchange(seat.connection, 0), now);
        seat.client.Disconnected();
        seat.greeted = false;
    }
    void Speak(Seat& seat) {
        if (seat.greeted) for (auto& part : seat.words.Take()) Require(host.Received(seat.connection, PackMessage(MatchPlayMessage{seat.Match().id, std::move(part)}), now), "the game's words are refused");
    }
    void Hear(Seat& seat, const std::string& message) {
        if (MessageType(message) == RoomMessage::MatchData) { // 由网络线程直接交给游戏，不经过 RoomClient
            const auto data = UnpackMessage<MatchDataMessage>(message);
            const auto fresh = data ? seat.words.Read(data->part) : std::nullopt;
            Require(fresh.has_value(), "the host's words are broken");
            seat.said += *fresh;
            return;
        }
        if (MessageType(message) == RoomMessage::MatchFile) return; // 地图也是网络线程收的
        Require(seat.client.Received(message), seat.name + " refuses message " + std::to_string(static_cast<int>(static_cast<unsigned char>(message[0]))));
        if (MessageType(message) == RoomMessage::Match && !std::exchange(seat.greeted, true)) { seat.words.Again(); if (seat.Match().stage == Stage::Playing) Speak(seat); }
    }
    void Talk() { // 把话都送到
        for (bool any = true; any;) {
            any = false;
            for (auto& seat : seats) for (auto& message : seat->client.TakeOutgoing()) {
                any = true;
                if (seat->connection) Require(host.Received(seat->connection, message, now), "the host refuses " + seat->name);
            }
            for (const auto& request : host.TakeRequests()) host.Decide(request.connection, true, now);
            for (const auto& out : host.TakeOutgoing()) for (auto& seat : seats) if (seat->connection == out.to) { any = true; Hear(*seat, *out.message); }
            for (const auto connection : host.TakeDropped()) for (auto& seat : seats) if (seat->connection == connection) {
                Require(seat->client.CurrentStage() == RoomClient::Stage::Ended, seat->name + " was thrown out");
                seat->connection = 0; // 他自己离开的
            }
        }
        for (auto& one : host.Matches().TakeWords()) words.push_back(std::move(one));
    }
    void Pass(std::int64_t ms) { // 过了这么久，房主那边隔几秒看一次
        for (const auto end = now + ms; now < end;) { now = (std::min)(end, now + 4'000); host.Matches().Beat(now); }
        Talk();
    }
    // 不经过 RoomClient 直接对房主说。
    template <class T> [[nodiscard]] bool Send(std::size_t i, const T& message) { return host.Received(seats[i]->connection, PackMessage(message), now); }
    [[nodiscard]] OfferMatchMessage Offer(const std::vector<std::size_t>& people) const {
        OfferMatchMessage offer{{}, signature.blockSize, signature.EncodeBlocks()};
        auto& terms = offer.terms;
        terms.map = {"arena.w3x", signature.sha256, signature.size};
        terms.game.version = "1.27.1.7085";
        terms.extras = {Services::MapTestExtras::Engine::Ydwe, {{"lua53.dll", 3}, {"yd_jass_api.dll", 4}}};
        terms.programs = {"loader.dll"};
        terms.check.size = static_cast<std::uint32_t>(signature.size);
        terms.table.layout = 3;
        terms.table.width = terms.table.height = 64;
        for (std::uint8_t i = 0; i < 5; ++i) terms.table.seats.push_back({i, static_cast<std::uint8_t>(i % 2), 1, i == 3});
        for (std::size_t i = 0; i < people.size(); ++i) terms.players.push_back({seats[people[i]]->Id(), static_cast<std::uint8_t>(i < 3 ? i : i + 1)});
        return offer;
    }
    void Begin(std::size_t starter, const std::vector<std::size_t>& people) {
        seats[starter]->client.Matches().Offer(Offer(people));
        Talk();
        for (const auto i : people) Require(seats[i]->Match().stage == Stage::Asking && seats[i]->Match().starter == seats[starter]->Id(), "everybody hears of it");
    }
    [[nodiscard]] State StateOf(std::size_t i, std::size_t seen = 0) const { return seats[seen]->Match().Find(seats[i]->Id())->state; }
    // 一路走到开局：地图在房主这里，大家都同意，都准备好。
    RoomMatchHost::Opening Play(std::size_t starter, const std::vector<std::size_t>& people) {
        Begin(starter, people);
        host.Matches().HaveFile(signature.sha256, root / "made.w3x");
        for (const auto i : people) {
            if (i != starter) seats[i]->client.Matches().Answer(true);
            seats[i]->client.Matches().Report(State::Ready, 100);
        }
        Talk();
        auto opening = host.Matches().TakeOpening();
        Require(opening && opening->id == seats[0]->Match().id && host.Matches().Playing(), "the match opens");
        return std::move(*opening);
    }
    void Say(std::size_t i, std::string_view text, bool last = false) { // 他的魔兽对主机说
        auto& seat = *seats[i];
        if (!text.empty()) Require(seat.words.Write(text), "too much");
        if (last) seat.words.End();
        Speak(seat);
        Talk();
    }
    [[nodiscard]] std::string Heard(std::size_t i) { // 主机听到他说的；"|"：他断开了
        std::string text;
        for (const auto& one : std::exchange(words, {})) if (one.member == seats[i]->Id()) text += one.bytes.empty() ? "|" : one.bytes;
        return text;
    }
};

// 从发起到打完：地图从发起的人那里来，中间传给别人，主机的话各到各处。
void TestWhole() {
    Room room(4, "whole");
    auto& matches = room.host.Matches();
    for (const auto& seat : room.seats) Require(seat->client.Matches().Able() && seat->client.Matches().Invitable().size() == 4 && seat->Match().stage == Stage::None, "everybody may be asked");
    room.Begin(1, {1, 0, 2});
    const auto id = room.seats[1]->Match().id;
    Require(id && room.StateOf(1) == State::Fetching && room.StateOf(2) == State::Asked && room.seats[3]->Match().id == id, "who is asked");
    Require(room.seats[1]->client.Matches().Agreed() && !room.seats[2]->client.Matches().Agreed(), "who starts agrees");
    // 房主没有这份地图，跟发起的人要。
    const auto fetch = matches.TakeFetch();
    Require(fetch && fetch->sha256 == room.signature.sha256 && fetch->blocks.size() == 6 && !matches.TakeFetch(), "the host asks for the map");
    auto assembly = FileAssembly::Start(room.root / "host.w3x", *fetch, {});
    Require(assembly.Succeeded(), "start");
    matches.Ask({{0, 2}, {4, 2}});
    std::size_t given = 0;
    const auto give = [&] { // 发起的人把要的给他，由网络线程做
        for (const auto& out : room.host.TakeOutgoing()) {
            const auto ask = UnpackMessage<AskMatchBlocksMessage>(*out.message);
            if (!ask) { for (auto& seat : room.seats) if (seat->connection == out.to) room.Hear(*seat, *out.message); continue; }
            Require(out.to == room.seats[1]->connection, "only who starts is asked");
            BlockFeed feed(fetch, room.root / "made.w3x");
            Require(feed.Want(ask->ranges), "ranges");
            while (feed.Waiting()) {
                auto block = feed.Next();
                Require(block && room.Send(1, GiveMatchBlockMessage{fetch->sha256, block->index, std::move(block->bytes)}), "give");
                ++given;
            }
        }
        for (const auto& block : matches.TakeBlocks()) Require(assembly.value->Write(block.block, block.bytes).Succeeded(), "write");
    };
    give();
    matches.Ask({{2, 2}});
    give();
    Require(given == 6 && assembly.value->Complete() && assembly.value->Finish().Succeeded(), "the map is here");
    // 有人先答应了，地图一到就给他。
    auto& two = room.seats[2]->client.Matches();
    two.Answer(true);
    room.Talk();
    Require(two.Agreed() && room.StateOf(2, 3) == State::Fetching && room.Send(2, WantMatchFileMessage{}), "agree");
    Require(room.host.TakeOutgoing().empty() && !room.host.NextFileData(room.seats[2]->connection), "wait for the map");
    matches.HaveFile(fetch->sha256, room.root / "host.w3x");
    std::optional<MatchFileMessage> info;
    for (const auto& out : room.host.TakeOutgoing()) if (out.to == room.seats[2]->connection) info = UnpackMessage<MatchFileMessage>(*out.message);
    Require(info && info->map.sha256 == fetch->sha256 && room.Send(2, WantMatchBlocksMessage{fetch->sha256, {{1, 1}, {5, 1}}}), "what it is made of");
    std::string got;
    while (const auto block = room.host.NextFileData(room.seats[2]->connection)) {
        const auto data = UnpackMessage<MatchBlockMessage>(*block->message);
        Require(data && block->way.kind == MessageWay::Kind::Bulk, "a block");
        got += data->bytes;
    }
    Require(got == room.map.substr(kFileBlockBytes, kFileBlockBytes) + room.map.substr(5 * kFileBlockBytes), "the blocks asked for");
    // 有哪些块只说一遍；他那边没成、重新答应了，或者断线重来，才再说。
    const auto asked = [&] {
        std::size_t infos = 0;
        Require(room.Send(2, WantMatchFileMessage{}), "ask for the map");
        for (const auto& out : room.host.TakeOutgoing()) infos += MessageType(*out.message) == RoomMessage::MatchFile;
        return infos;
    };
    Require(asked() == 0 && asked() == 0, "said once");
    two.Report(State::Unable, 0, "disk full");
    room.Talk();
    two.Answer(true);
    room.Talk();
    Require(room.StateOf(1, 3) == State::Fetching && asked() == 1 && asked() == 0, "he tries again");
    room.Cut(2);
    room.Connect(2);
    room.Talk();
    Require(asked() == 1 && asked() == 0, "a new connection");
    // 收到一半换了连接：他知道有哪些块，直接要缺的；旧连接上要的不再给。
    const auto next = [&] {
        const auto block = room.host.NextFileData(room.seats[2]->connection);
        const auto data = block ? UnpackMessage<MatchBlockMessage>(*block->message) : std::nullopt;
        return data ? static_cast<int>(data->block) : -1;
    };
    Require(room.Send(2, WantMatchBlocksMessage{fetch->sha256, {{0, 3}}}) && next() == 0, "the first block");
    room.Cut(2);
    room.Connect(2);
    room.Talk();
    Require(next() == -1, "nothing is pushed at him");
    Require(room.Send(2, WantMatchBlocksMessage{fetch->sha256, {{2, 1}}}) && next() == 2 && next() == -1, "he goes on where he was");
    Require(room.Send(3, WantMatchBlocksMessage{fetch->sha256, {{2, 1}}}) && !room.host.NextFileData(room.seats[3]->connection), "a stranger gets no blocks");
    // 没被请的人要不到地图；没答应的要等答应了才给。
    Require(room.Send(3, WantMatchFileMessage{}) && room.host.TakeOutgoing().empty() && room.Send(0, WantMatchFileMessage{}) && room.host.TakeOutgoing().empty(), "a stranger gets no map");
    two.Report(State::Fetching, 40);
    room.Talk();
    Require(room.seats[1]->Match().Find(room.seats[2]->Id())->percent == 40, "how far he is");
    two.Report(State::Ready, 100, "another patch");
    room.seats[1]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    Require(room.seats[3]->Match().Find(room.seats[2]->Id())->note == "another patch" && !matches.TakeOpening(), "the host has not answered yet");
    room.seats[0]->client.Matches().Answer(true);
    for (auto& message : room.seats[0]->client.TakeOutgoing()) Require(room.host.Received(room.seats[0]->connection, message, room.now), "answer");
    std::size_t files = 0;
    for (const auto& out : room.host.TakeOutgoing()) {
        if (MessageType(*out.message) == RoomMessage::MatchFile) { ++files; Require(out.to == room.seats[0]->connection, "for him"); continue; }
        for (auto& seat : room.seats) if (seat->connection == out.to) room.Hear(*seat, *out.message);
    }
    Require(files == 1, "now he gets it");
    room.seats[0]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    const auto opening = matches.TakeOpening();
    Require(opening && opening->id == id && !matches.TakeOpening() && opening->game.seats == std::vector<std::size_t>{0, 1, 2}, "it starts by itself");
    Require(opening->members == std::vector<std::uint32_t>{room.seats[1]->Id(), 0, room.seats[2]->Id()}, "who sits where");
    for (std::size_t i = 0; i < 3; ++i) {
        const auto member = opening->members[i] ? opening->members[i] : room.seats[0]->Id();
        const auto folder = MatchFolder(room.seats[2]->Match(), member);
        Require(folder.size() == 16 && opening->game.PathOf(i) == "Maps\\Audastra\\" + folder + "\\test.w3x" && opening->game.PathOf(i) == MatchGamePath(room.seats[3]->Match(), member)
            && opening->game.PathOf(i) != opening->game.PathOf((i + 1) % 3), "where each of them keeps the map");
    }
    Require(room.seats[2]->Match().stage == Stage::Playing && !room.seats[2]->client.Matches().Go(), "not before the host is open");
    matches.Opened(id, 4711);
    room.Talk();
    for (std::size_t i = 0; i < 4; ++i) Require(room.seats[i]->client.Matches().Go().has_value() == (i < 3), "who plays");
    const auto& own = *room.seats[0]->client.Matches().Go();
    const auto& guest = *room.seats[2]->client.Matches().Go();
    Require(own.port == 4711 && !guest.port && own.key == opening->game.key + 1 && guest.key == opening->game.key + 2 && guest.name == "member 2", "how to get in");
    Require(MatchAnnouncement(room.seats[2]->Match(), room.seats[2]->Id(), guest.key, 5000) == Match::Announcement(opening->game, 2, 5000), "everybody announces the same match");
    // 说话。
    room.Say(2, "hello");
    matches.Said(id, room.seats[2]->Id(), "welcome");
    matches.Said(id, room.seats[1]->Id(), "you too");
    room.Talk();
    Require(room.Heard(2) == "hello" && room.seats[2]->said == "welcome" && room.seats[1]->said == "you too", "words");
    // 发生的事：主机按它自己的顺序数人，到房间里换成名单里的第几个。
    News apart{News::Kind::OutOfStep, Match::GameHost::kNobody, 0, 5'000, {{0, 1}, {2}}};
    matches.Told(id, {{News::Kind::Started, Match::GameHost::kNobody, 0, 0, {}}, apart}, {10, 9, 1});
    matches.Told(id, {}, {20, 19, 1});
    room.Talk();
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& heard = room.seats[i]->client.Matches();
        Require(heard.Rows().size() == 2 && heard.Rows()[1].sides == apart.sides && heard.Rows()[1].at == 5'000 && heard.Count().steps == 20 && heard.Count().apart == 1, "news");
    }
    Require(room.seats[3]->client.Matches().Rows().empty(), "only for those who play");
    room.Say(2, "bye", true);
    Require(room.Heard(2) == "bye|", "his game left");
    matches.Told(id, {{News::Kind::Over, Match::GameHost::kNobody, 0, 6'000, {}}}, {30, 29, 1});
    room.Talk();
    Require(room.seats[3]->Match().stage == Stage::Over && room.seats[3]->Match().ending == Ending::Played && room.seats[2]->client.Matches().Rows().size() == 3, "played to the end");
}

void TestAnswers() {
    Room room(4, "answers");
    auto& matches = room.host.Matches();
    room.Begin(1, {1, 2, 3});
    const auto id = room.seats[1]->Match().id;
    matches.HaveFile(room.signature.sha256, room.root / "made.w3x");
    // 答应的必须是这一局、这一份。
    Require(room.Send(2, AnswerMatchMessage{id + 1, room.signature.sha256, true}) && room.Send(2, AnswerMatchMessage{id, std::string(64, 'a'), true}), "old answers are ignored");
    Require(room.Send(0, AnswerMatchMessage{id, room.signature.sha256, true}) && room.Send(0, ReportMatchMessage{id, State::Ready, 100}), "nobody asked him");
    room.Talk();
    Require(room.StateOf(2) == State::Asked && room.seats[0]->Match().players.size() == 3, "nobody has agreed");
    Require(room.Send(2, ReportMatchMessage{id, State::Ready, 100}), "report");
    room.Talk();
    Require(room.StateOf(2) == State::Asked, "ready without agreeing");
    // 不参加，又改主意；来不了；再试。
    auto& two = room.seats[2]->client.Matches();
    auto& three = room.seats[3]->client.Matches();
    two.Answer(false);
    three.Answer(false);
    room.seats[1]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    Require(room.StateOf(2) == State::Declined && !two.Agreed() && !matches.TakeOpening(), "declined; the starter decides");
    two.Answer(true);
    two.Report(State::Unable, 0, std::string(280, 'x') + std::string(20, '\xe4') + "tail");
    room.Talk();
    Require(room.StateOf(2) == State::Unable && room.seats[1]->Match().Find(room.seats[2]->Id())->note.size() <= MatchPlayer::kMaximumNote, "he cannot");
    two.Answer(true);
    two.Report(State::Ready, 100);
    room.Talk();
    Require(room.StateOf(2) == State::Ready && !matches.TakeOpening(), "he can now");
    // 只有发起的人和房主能说开始、结束。
    two.Act(ActMatchMessage::Action::Begin);
    two.Act(ActMatchMessage::Action::Stop);
    room.Talk();
    Require(room.seats[0]->Match().stage == Stage::Asking && !matches.TakeOpening(), "not his to start");
    // 答应以后还可以不参加；再答应从头来。
    two.Answer(false);
    Require(!two.Agreed() && two.Current().Find(room.seats[2]->Id())->state == State::Declined, "his own editor does not wait for the host");
    room.Talk();
    Require(room.StateOf(2) == State::Declined, "he withdraws");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Start); // 这一句只在主机开了以后有用
    room.Talk();
    Require(!matches.TakeOpening(), "the wrong word");
    two.Answer(true);
    two.Report(State::Ready, 100);
    room.Talk();
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Begin);
    room.Talk();
    const auto opening = matches.TakeOpening();
    Require(opening && opening->game.seats == std::vector<std::size_t>{0, 1} && room.StateOf(3) == State::Missed && room.StateOf(2) == State::Playing, "start without him");
    // 开打以后：再说开始是告诉主机别等了；游戏没打开的人说一声，主机就不等他；没答应的不会收到开始。
    matches.Opened(id, 1);
    two.Report(State::Unable, 0, "no game");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Begin);
    room.Talk();
    Require(room.StateOf(2) == State::Unable && room.Heard(2) == "|" && !matches.TakeStart() && !three.Go(), "his game did not open");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Start);
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::GoOn);
    room.Talk();
    Require(matches.TakeStart() && !matches.TakeStart() && matches.TakeGoOn() && !matches.TakeGoOn(), "after the start");
    // 房主结束它。
    room.seats[0]->client.Matches().Act(ActMatchMessage::Action::Stop);
    room.Talk();
    Require(room.seats[2]->Match().stage == Stage::Over && room.seats[2]->Match().ending == Ending::Stopped && room.seats[2]->Match().endedBy == room.seats[0]->Id(), "stopped by the host");
    // 完了才能有下一局；同时只有一局。
    room.Begin(2, {2, 1});
    Require(room.seats[2]->Match().id != id && !room.seats[1]->client.Matches().Agreed() && !room.seats[1]->client.Matches().Go(), "a new match asks again");
    room.seats[1]->client.Matches().Offer(room.Offer({1, 3}));
    room.Talk();
    Require(room.seats[1]->Match().starter == room.seats[2]->Id(), "one at a time");
    // 发起的人做不成，这一局就算了。
    two.Report(State::Unable, 0, "disk full");
    room.Talk();
    Require(room.seats[1]->Match().ending == Ending::Failed && room.seats[1]->Match().note == "disk full", "the starter cannot");
}

// 断线、换路、离开。
void TestConnections() {
    Room room(4, "connections");
    auto& matches = room.host.Matches();
    // 答应以后马上断线：接上以后会再说一遍。
    room.Begin(1, {1, 2, 3});
    room.seats[2]->client.Matches().Answer(true);
    (void)room.seats[2]->client.TakeOutgoing(); // 没送到
    room.Cut(2);
    room.Talk();
    Require(room.StateOf(2) == State::Asked && room.seats[1]->client.Matches().Invitable().size() == 3, "he is away");
    room.seats[2]->client.Matches().Report(State::Ready, 100, "another patch");
    room.Connect(2);
    room.Talk();
    Require(room.StateOf(2) == State::Ready && room.seats[1]->Match().Find(room.seats[2]->Id())->note == "another patch", "said again");
    // 发起的人换了一条路：没要完的地图再要。
    Require(matches.TakeFetch() && !matches.TakeFetch(), "fetch");
    const auto old = room.seats[1]->connection;
    room.seats[1]->connection = room.next++;
    room.host.Connected(room.seats[1]->connection);
    room.seats[1]->client.Moved();
    for (auto& message : room.seats[1]->client.TakeOutgoing()) Require(room.host.Received(room.seats[1]->connection, message, room.now), "hello again");
    Require(room.host.TakeDropped() == std::vector<RoomHost::Connection>{old}, "the old way is closed");
    room.Talk();
    Require(room.seats[1]->client.Matches().Able() && matches.TakeFetch() != nullptr, "asked again");
    matches.HaveFile(room.signature.sha256, room.root / "made.w3x");
    room.seats[1]->client.Matches().Report(State::Ready, 100);
    room.seats[3]->client.Matches().Answer(true);
    room.seats[3]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    auto opening = matches.TakeOpening();
    Require(opening.has_value(), "open");
    const auto id = opening->id;
    // 主机开好的时候他正好不在。
    room.Cut(3);
    matches.Opened(id, 9);
    matches.Said(id, room.seats[3]->Id(), "one ");
    matches.Told(id, {{News::Kind::Arrived, 0, 0, 0, {}}}, {});
    room.Talk();
    Require(!room.seats[3]->client.Matches().Go(), "he is away");
    room.Connect(3);
    room.Talk();
    Require(room.seats[3]->client.Matches().Go() && room.seats[3]->said == "one " && room.seats[3]->client.Matches().Rows().size() == 1, "everything is told again");
    // 补发的修改可能有几十 MB：一起测试的事都排在它们前面，紧跟着“欢迎”。
    room.Cut(3);
    room.Connect(3);
    for (auto& message : room.seats[3]->client.TakeOutgoing()) Require(room.host.Received(room.seats[3]->connection, message, room.now), "hello");
    std::vector<RoomMessage> heard;
    for (const auto& out : room.host.TakeOutgoing()) for (auto& seat : room.seats) if (seat->connection == out.to) {
        if (seat == room.seats[3]) heard.push_back(*MessageType(*out.message));
        room.Hear(*seat, *out.message);
    }
    const auto list = std::ranges::find(heard, RoomMessage::Members);
    Require(heard.size() > 4 && heard[0] == RoomMessage::Welcome && heard[1] == RoomMessage::Match && list != heard.end()
        && std::ranges::count(heard.begin(), list, RoomMessage::MatchGo) == 1 && std::none_of(list, heard.end(), RoomMatchClient::Mine), "the match comes first");
    // 打的时候断开几次，话不缺也不重。
    std::string hostSaid = room.seats[3]->said, gameSaid;
    std::mt19937 random(5);
    for (int round = 0; round < 600; ++round) {
        if (random() % 40 == 0) { if (room.seats[3]->connection) room.Cut(3); else room.Connect(3); }
        const auto line = std::to_string(round) + ",";
        matches.Said(id, room.seats[3]->Id(), line);
        hostSaid += line;
        if (random() % 2) { room.Say(3, line); gameSaid += line; }
        room.now += 50;
        room.Talk();
    }
    if (!room.seats[3]->connection) { room.Connect(3); room.Talk(); }
    room.Say(3, "end");
    Require(room.seats[3]->said == hostSaid && room.Heard(3) == gameSaid + "end", "words across breaks");
    // 离开房间的人，主机那边当他断开。
    room.seats[3]->client.Leave();
    room.Talk();
    Require(room.Heard(3) == "|" && matches.Playing(), "he left the room");
    // 主机不要他了：最后几句送到。
    matches.Said(id, room.seats[2]->Id(), "last words");
    matches.Said(id, room.seats[2]->Id(), {});
    matches.Said(id, room.seats[2]->Id(), "too late");
    room.Talk();
    Require(room.seats[2]->said == "last words" && room.seats[2]->words.Finished(), "the host closes him");
    // 发起的人还没开打就离开了：这一局取消。
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Stop);
    room.Talk();
    room.Begin(1, {1, 2});
    room.seats[1]->client.Leave();
    room.Talk();
    Require(room.seats[2]->Match().stage == Stage::Over && room.seats[2]->Match().ending == Ending::Failed, "nobody to start it");
    // 发起的时候他正好断线：回来以后再问他一次，不会变成“不参加”。
    Room away(3, "away");
    away.Cut(2);
    away.seats[1]->client.Matches().Offer(away.Offer({1, 2}));
    away.Talk();
    Require(away.StateOf(2) == State::Unable, "he is not here");
    away.Connect(2);
    away.Talk();
    Require(away.StateOf(2) == State::Asked && away.StateOf(2, 2) == State::Asked, "asked when he comes");
    // 换了房主：新房主不知道有这一局。他让人进来时说一次，名单变了再说一次，后面还会说：为什么停下来一直看得到。
    room.Begin(2, {2, 0});
    const auto before = room.seats[2]->Match().id;
    for (std::uint32_t people = 1; people <= 3; ++people) {
        MatchMessage fresh;
        fresh.able.assign(people, room.seats[2]->Id());
        Require(room.seats[2]->client.Received(PackMessage(fresh)) && room.seats[2]->client.Matches().Invitable().size() == people, "another host speaks");
        const auto& ended = room.seats[2]->Match();
        Require(ended.id == before && ended.stage == Stage::Over && ended.ending == Ending::Failed && ended.note == "房间换了房主，这一局到此为止", "why it is over");
    }
    // 打完了的那一局也一样，结果还在。
    Room done(2, "done");
    const auto last = done.Play(0, {0, 1}).id;
    done.host.Matches().Told(last, {{News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}}}, {30, 29, 0});
    done.Talk();
    Require(done.seats[1]->client.Received(PackMessage(MatchMessage{})) && done.seats[1]->Match().id == last && done.seats[1]->Match().ending == Ending::Played, "the result stays");
}

// 每个阶段都有时限和出路：谁不见了，都不会让别人一直等，也不会挡着别人发起新的。
void TestWaiting() {
    using Action = ActMatchMessage::Action;
    Room room(4, "waiting");
    auto& matches = room.host.Matches();
    // 发起的人断线不回来：过一会儿提议就没了。
    room.Begin(1, {1, 2, 3});
    room.Cut(1);
    room.Pass(50'000);
    Require(room.StateOf(1) == State::Fetching && room.seats[0]->Match().stage == Stage::Asking, "he may come back");
    room.Connect(1);
    room.Talk();
    room.Pass(50'000);
    Require(room.seats[0]->Match().stage == Stage::Asking, "he came back in time");
    room.Cut(1);
    room.Pass(70'000);
    Require(room.seats[2]->Match().stage == Stage::Over && room.seats[2]->Match().ending == Ending::Failed && room.seats[2]->Match().note == "发起的人断线了", "nobody waits for ever");
    room.Connect(1);
    room.Talk();
    Require(room.seats[1]->Match().stage == Stage::Over && !room.seats[1]->client.Matches().Agreed(), "he hears of it");
    // 答应了的人断线：先标成来不了；接上以后他会再说一遍。
    room.Begin(2, {2, 1, 3});
    matches.HaveFile(room.signature.sha256, room.root / "made.w3x");
    auto& one = room.seats[1]->client.Matches();
    one.Answer(true);
    one.Report(State::Ready, 100);
    room.seats[2]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    room.Cut(1);
    room.Pass(70'000);
    Require(room.StateOf(1) == State::Unable && room.StateOf(3) == State::Asked && room.seats[2]->Match().stage == Stage::Asking, "he is gone, the others go on");
    room.Connect(1);
    room.Talk();
    Require(room.StateOf(1) == State::Ready, "back again");
    // 发起以后谁都不动：自己结束，别人才能发起新的。正在传地图就不算没有动静。
    room.Pass(14 * 60'000);
    Require(room.seats[0]->Match().stage == Stage::Asking, "somebody may still answer");
    room.seats[3]->client.Matches().Answer(true);
    Require(room.host.Matches().Current().stage == Stage::Asking, "still there");
    room.Talk();
    Require(room.Send(3, WantMatchFileMessage{}) && room.Send(3, WantMatchBlocksMessage{room.signature.sha256, {{0, 6}}}), "he fetches the map");
    for (int i = 0; i < 3; ++i) { Require(room.host.NextFileData(room.seats[3]->connection).has_value(), "a block"); room.Pass(10 * 60'000); }
    Require(room.seats[0]->Match().stage == Stage::Asking, "the map is on its way");
    room.Pass(16 * 60'000);
    Require(room.seats[0]->Match().stage == Stage::Over && room.seats[0]->Match().ending == Ending::Failed, "nobody cares any more");

    // 开打以后，还在等大家的游戏进来的时候有人断线：主机不再等他，名单上写着。
    auto opening = room.Play(1, {1, 0, 2, 3});
    matches.Opened(opening.id, 1);
    room.Talk();
    room.Cut(2);
    room.Pass(50'000);
    Require(room.Heard(2).empty() && matches.Playing(room.seats[2]->Id()), "he may come back");
    room.Pass(20'000);
    Require(room.Heard(2) == "|" && room.StateOf(2) == State::Unable && !matches.Playing(room.seats[2]->Id()), "the game does not wait for him");
    room.Connect(2);
    room.Talk();
    Require(room.StateOf(2) == State::Unable && room.seats[2]->words.Finished(), "his game is over");
    // 房主自己的游戏没打开，也说得出来。
    room.seats[0]->client.Matches().Report(State::Unable, 0, "no game");
    room.Talk();
    Require(room.words.size() == 1 && room.words.front().member == 0 && room.words.front().bytes.empty() && room.StateOf(0) == State::Unable, "the host's own game");
    room.words.clear();
    // 发起的人还在时，别人结束不了；他不在了，在打的人就可以。
    auto& three = room.seats[3]->client.Matches();
    three.Act(Action::Stop);
    room.Talk();
    Require(matches.Playing(), "not his to end");
    room.Cut(1);
    room.Pass(4'000);
    room.seats[2]->client.Matches().Act(Action::Stop); // 他已经不在打了
    room.Talk();
    Require(matches.Playing(), "not his any more");
    three.Act(Action::Stop);
    room.Talk();
    Require(room.seats[3]->Match().ending == Ending::Stopped && room.seats[3]->Match().endedBy == room.seats[3]->Id(), "nobody is left waiting");
    room.Connect(1);
    room.Talk();

    // 一个人的游戏都没进来就完了：没测成。开了局再完的，才算打完；打过的人走了，名单上还是参加过。
    opening = room.Play(1, {1, 2});
    matches.Opened(opening.id, 1);
    matches.Told(opening.id, {{News::Kind::WrongMap, 1, 0, 0, {}}}, {});
    room.Talk();
    Require(room.StateOf(2) == State::Unable && room.StateOf(1) == State::Playing && room.Heard(2) == "|", "his Warcraft has another map");
    // 房主没有参加，也知道进展：发起的人不在时靠他决定还等不等。旁边看着的人不用知道。
    Require(room.seats[0]->client.Matches().Rows().size() == 1 && room.seats[3]->client.Matches().Rows().empty(), "the host hears what happens");
    matches.Told(opening.id, {{News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}}}, {});
    room.Talk();
    Require(room.seats[1]->Match().ending == Ending::Failed && !room.seats[1]->Match().note.empty(), "nobody came in");
    opening = room.Play(1, {1, 2});
    matches.Opened(opening.id, 1);
    matches.Told(opening.id, {{News::Kind::Started, Match::GameHost::kNobody, 0, 0, {}}}, {});
    room.Talk();
    room.seats[2]->client.Matches().Report(State::Unable, 0, "closed");
    room.Cut(1);
    room.Pass(70'000);
    Require(room.StateOf(2) == State::Playing && room.Heard(2).empty() == false && !matches.Playing(room.seats[1]->Id()) && room.StateOf(1) == State::Playing, "they were in it");
    matches.Told(opening.id, {{News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}}}, {20, 19, 0});
    room.Talk();
    Require(room.seats[2]->Match().ending == Ending::Played, "played");
    // 开局了，可是谁都没读完图：不能说打完了。
    room.Connect(1);
    room.Talk();
    opening = room.Play(1, {1, 2});
    matches.Opened(opening.id, 1);
    matches.Told(opening.id, {{News::Kind::Started, Match::GameHost::kNobody, 0, 0, {}}, {News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}}}, {});
    room.Talk();
    Require(room.seats[2]->Match().ending == Ending::Failed && room.seats[2]->Match().note == "图还没读完，大家的游戏就都断开了", "nobody has played");
}

// 还没开局，魔兽就断开了：他的编辑器说得出为什么就写那一句；没有人说，过几秒照看到的写，主机不再等他。又进来了的不算。
void TestLobby() {
    Room room(4, "lobby");
    auto& matches = room.host.Matches();
    auto opening = room.Play(1, {1, 0, 2, 3});
    const auto news = [&](News::Kind kind, std::size_t seat) {
        const auto player = std::ranges::find(opening.members, seat ? room.seats[seat]->Id() : 0);
        return News{kind, static_cast<std::size_t>(player - opening.members.begin()), 1, 0, {}};
    };
    const News begun{News::Kind::Started, Match::GameHost::kNobody, 0, 0, {}}, over{News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}};
    const auto note = [&](std::size_t seat) { return room.seats[2]->Match().Find(room.seats[seat]->Id())->note; };
    const std::string seen = "他的魔兽进了大厅，还没开局就断开了";
    matches.Opened(opening.id, 1);
    for (std::size_t i = 0; i < 4; ++i) matches.Told(opening.id, {news(News::Kind::Arrived, i), news(News::Kind::Left, i)}, {});
    matches.Told(opening.id, {news(News::Kind::Arrived, 3)}, {});
    room.Pass(4'000);
    for (std::size_t i = 0; i < 4; ++i) Require(room.StateOf(i) == State::Playing, "their editors may still say why");
    room.seats[2]->client.Matches().Report(State::Unable, 0, "closed");
    room.Talk();
    room.Pass(4'000);
    Require(note(0) == seen && note(1) == seen && note(2) == "closed" && room.StateOf(3) == State::Playing, "why they are not in it");
    Require(room.words.size() == 3 && std::ranges::all_of(room.words, [](const auto& one) { return one.bytes.empty(); }), "the game waits for none of the three");
    // 开了局才走的，是参加过的。
    matches.Told(opening.id, {begun, news(News::Kind::Left, 3)}, {});
    room.Pass(20'000);
    Require(room.StateOf(3) == State::Playing, "he was in it");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Stop);
    room.Talk();
    // 断开以后马上就开局了，或者大家都断开、这一局就完了：当场写上。
    opening = room.Play(1, {1, 2, 3});
    matches.Opened(opening.id, 1);
    matches.Told(opening.id, {news(News::Kind::Left, 3), begun}, {});
    room.Talk();
    Require(note(3) == seen && room.StateOf(1) == State::Playing, "it began without him");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Stop);
    room.Talk();
    opening = room.Play(1, {1, 2});
    matches.Opened(opening.id, 1);
    matches.Told(opening.id, {news(News::Kind::Left, 1), news(News::Kind::Left, 2), over}, {});
    room.Talk();
    Require(room.seats[2]->Match().ending == Ending::Failed && note(1) == seen && note(2) == seen, "nobody stayed");
}

// 同意只对这一局有效：旧的送回来不算，反悔的、没送到的都会对上。
void TestConsent() {
    using Action = ActMatchMessage::Action;
    Room room(3, "consent");
    auto& matches = room.host.Matches();
    auto& two = room.seats[2]->client.Matches();
    room.Begin(1, {1, 2});
    two.Answer(true);
    room.Talk();
    const auto old = room.seats[2]->Match();
    room.seats[1]->client.Matches().Act(Action::Stop);
    room.Talk();
    Require(!two.Agreed(), "the match is over, so is the consent");
    room.Begin(1, {1, 2});
    const auto now = room.seats[2]->Match();
    // 被改过的房主把上一局又送来。
    auto again = old;
    const auto hear = [&](const RoomMatch& match) { return room.seats[2]->client.Received(PackMessage(MatchMessage{match, {}})); };
    for (const auto stage : {Stage::Asking, Stage::Playing}) {
        again.stage = stage;
        Require(hear(again) && !two.Agreed() && two.Current().stage == Stage::Over && room.seats[2]->client.Received(PackMessage(MatchGoMessage{again.id, 5, "x", 6})) && !two.Go(), "an old consent is worth nothing");
    }
    Require(hear(now) && two.Current().stage == Stage::Over, "a match which was replaced does not come back either");
    // 换了发起的人就不是原来那一局。
    Room other(3, "starter");
    other.Begin(1, {1, 2});
    auto changed = other.seats[2]->Match();
    changed.starter = other.seats[2]->Id();
    Require(!other.seats[2]->client.Received(PackMessage(MatchMessage{changed, {}})), "somebody else started it");
    // 名单里没有本机：叫本机开游戏也不开。
    MatchMessage stranger{other.seats[0]->Match(), {}};
    stranger.match.stage = Stage::Playing;
    Require(other.seats[0]->client.Received(PackMessage(stranger)) && other.seats[0]->client.Received(PackMessage(MatchGoMessage{stranger.match.id, 5, "x", 6})) && !other.seats[0]->client.Matches().Go(), "he is not in it");

    // 答应、反悔正好在断线的时候：接上以后和房主对一遍。
    auto& ben = other.seats[2]->client.Matches();
    ben.Answer(true);
    other.Talk();
    other.host.Matches().HaveFile(other.signature.sha256, other.root / "made.w3x");
    ben.Report(State::Ready, 100);
    other.Talk();
    ben.Answer(false);
    (void)other.seats[2]->client.TakeOutgoing(); // 没送到
    other.Cut(2);
    other.Talk();
    Require(other.StateOf(2, 1) == State::Ready, "the host does not know yet"); // 从发起的人那里看：房主那个刚才被骗过了
    other.Connect(2);
    other.Talk();
    Require(other.StateOf(2, 1) == State::Declined && !ben.Agreed(), "now he does");
    // 他说不来的时候，那边正好开打了。
    ben.Answer(true);
    ben.Report(State::Ready, 100);
    other.Talk();
    ben.Answer(false);
    const auto late = other.seats[2]->client.TakeOutgoing();
    other.seats[1]->client.Matches().Report(State::Ready, 100);
    for (auto& message : other.seats[1]->client.TakeOutgoing()) Require(other.host.Received(other.seats[1]->connection, message, other.now), "ready");
    Require(other.host.Matches().TakeOpening().has_value(), "it opens");
    for (const auto& message : late) Require(other.host.Received(other.seats[2]->connection, message, other.now), "too late");
    other.Talk();
    Require(other.StateOf(2, 1) == State::Unable && other.Heard(2) == "|" && !ben.Go() && other.host.Matches().Playing(), "the others need not wait for him");
    // 断线时按的“结束测试”，接上以后算数。
    other.Cut(1);
    other.seats[1]->client.Matches().Act(Action::Stop);
    other.Talk();
    Require(other.host.Matches().Playing(), "not heard yet");
    other.Connect(1);
    other.Talk();
    Require(other.seats[2]->Match().ending == Ending::Stopped, "heard after all");

    // 两个人同时发起：没轮到的那个知道自己没成。没有发起过，却说是本机发起的：请房主撤掉。
    matches.HaveFile({}, {});
    room.seats[1]->client.Matches().Act(Action::Stop);
    room.Talk();
    room.seats[1]->client.Matches().Offer(room.Offer({1, 0}));
    two.Offer(room.Offer({2, 0}));
    room.Talk();
    Require(room.seats[0]->Match().starter == room.seats[1]->Id() && two.TakeRefused() && !two.TakeRefused() && !room.seats[1]->client.Matches().TakeRefused() && room.seats[1]->client.Matches().Agreed(), "one of them is first");
    room.seats[1]->client.Matches().Act(Action::Stop);
    room.Talk();
    Require(room.Send(2, room.Offer({2, 0})), "an offer his editor knows nothing of");
    room.Talk();
    Require(room.seats[2]->Match().stage == Stage::Over && room.seats[2]->Match().ending == Ending::Stopped, "called off");
    // 提议在路上断了。
    two.Offer(room.Offer({2, 0}));
    (void)room.seats[2]->client.TakeOutgoing();
    room.Cut(2);
    room.Connect(2);
    room.Talk();
    Require(two.TakeRefused() && room.seats[0]->Match().stage == Stage::Over, "it never arrived");
    // 旧版的编辑器接着开了房间：让人进来以后它不说一起测试的事，直接就是名单。不用等，这一局到此为止。
    const auto older = [&](std::size_t who) {
        room.Cut(who);
        room.Connect(who);
        for (auto& message : room.seats[who]->client.TakeOutgoing()) Require(room.host.Received(room.seats[who]->connection, message, room.now), "hello");
        for (const auto& out : room.host.TakeOutgoing()) for (auto& seat : room.seats)
            if (seat->connection == out.to && (seat != room.seats[who] || !RoomMatchClient::Mine(*MessageType(*out.message)))) room.Hear(*seat, *out.message);
    };
    room.now += 60'000; // 发起一局算很多句，见 TestLimits
    room.Begin(2, {2, 1});
    older(2);
    Require(!two.Able() && two.Current().stage == Stage::Over && two.Current().ending == Ending::Failed && !two.Current().note.empty() && !two.Agreed(), "he is not kept in it");
    // 又换回原来的房主：他还当这一局开着，这边告诉他不用等。还没开打，发起的人说了就是取消，别人说了只是少他一个。
    const auto back = [&] { room.Cut(2); room.Connect(2); room.Talk(); };
    Require(room.seats[0]->Match().stage == Stage::Asking, "the host knows nothing of it");
    back();
    Require(room.seats[0]->Match().stage == Stage::Over && room.seats[0]->Match().ending == Ending::Stopped, "nobody waits for who started it");
    room.Begin(1, {1, 2});
    two.Answer(true);
    room.Talk();
    older(2);
    Require(room.StateOf(2) == State::Fetching, "he is expected");
    back();
    Require(room.StateOf(2) == State::Declined && room.seats[0]->Match().stage == Stage::Asking && two.Current().stage == Stage::Over, "nobody waits for him");
    room.seats[1]->client.Matches().Act(Action::Stop);
    room.Talk();
    // 已经开打的，主机不再等他的游戏，别人接着打。
    for (const std::size_t starter : {1, 2}) {
        room.now += 60'000;
        matches.Opened(room.Play(starter, {1, 2, 0}).id, 4);
        room.Talk();
        room.words.clear();
        older(2);
        Require(matches.Playing(room.seats[2]->Id()) && two.Current().stage == Stage::Over && !two.Go(), "his game is over, the host still waits");
        back();
        Require(matches.Playing() && !matches.Playing(room.seats[2]->Id()) && room.StateOf(2) == State::Unable && room.Heard(2) == "|", "the others go on");
        two.Offer(room.Offer({2, 0})); // 在他这边早就完了，在房主那边还没有
        room.Talk();
        Require(!two.Current().Going() && two.Busy() && two.TakeRefused(), "he hears why nothing new begins");
        room.seats[0]->client.Matches().Act(Action::Stop);
        room.Talk();
    }
    // 发起的话正在路上，换成了旧版的房主：知道没有发起成。
    two.Offer(room.Offer({2, 0}));
    (void)room.seats[2]->client.TakeOutgoing();
    older(2);
    Require(two.TakeRefused(), "it never arrived either");
}

// 随便怎么说、怎么断：没有人因为别人说的话被赶出去，房间一直在。
void TestNoise() {
    std::size_t begun = 0, ended = 0;
    for (unsigned seed = 1; seed <= 12; ++seed) {
        Room room(5, "noise");
        auto& matches = room.host.Matches();
        std::mt19937 random(seed);
        const auto pick = [&](std::size_t count) { return static_cast<std::size_t>(random() % count); };
        const auto note = [&] { std::string text(pick(700), '\0'); for (auto& byte : text) byte = static_cast<char>(random()); return text; };
        for (int round = 0; round < 2'000; ++round) {
            const auto who = pick(5);
            auto& seat = *room.seats[who];
            auto& own = seat.client.Matches();
            const auto id = pick(10) ? matches.Current().id : random();
            const bool here = seat.connection != 0;
            switch (pick(20)) {
            case 0: { // 发起
                std::vector<std::size_t> people{who};
                for (std::size_t i = 0; i < 5; ++i) if (i != who && pick(2) && people.size() < 4) people.push_back(i);
                if (pick(4) || !here) own.Offer(room.Offer(people)); else Require(room.Send(who, room.Offer(people)), "an offer");
                break;
            }
            case 1: case 2: case 3: case 4: own.Answer(pick(8) != 0); break;
            case 5: case 6: case 7: case 8: case 9: if (own.Agreed()) own.Report(pick(25) ? State::Ready : State::Unable, 100, note()); break;
            case 10: if (here) Require(room.Send(who, ReportMatchMessage{id, static_cast<State>(2 + pick(3)), static_cast<std::uint8_t>(pick(101)), note()}), "a report"); break;
            case 11: if (pick(4) == 0) own.Act(static_cast<ActMatchMessage::Action>(pick(5))); break;
            case 12: case 13: if (matches.Current().Going()) matches.HaveFile(room.signature.sha256, room.root / "made.w3x"); break;
            case 14: if (who && here && pick(2)) room.Cut(who); break;
            case 15: case 16: if (!here) room.Connect(who); break;
            case 17: room.Pass(static_cast<std::int64_t>(pick(40'000))); break;
            case 18: if (auto opening = matches.TakeOpening()) { ++begun; if (pick(5)) matches.Opened(opening->id, 9); else matches.Failed(opening->id, note()); } break;
            default: { // 主机那边发生的事
                std::vector<News> news;
                for (auto count = pick(4); count; --count) news.push_back({static_cast<News::Kind>(pick(9)), pick(6), static_cast<std::uint32_t>(random()), 5, {{0, pick(6)}, {pick(6)}}});
                if (pick(12) == 0) news.push_back({News::Kind::Over, Match::GameHost::kNobody, 0, 0, {}});
                const bool before = matches.Playing();
                matches.Told(matches.Current().id, news, {random() % 100, 0, 0});
                ended += before && !matches.Playing();
            }
            }
            room.now += 200;
            room.Talk(); // 有谁不接受，这里就会说出来
        }
        for (std::size_t i = 0; i < 5; ++i) { if (!room.seats[i]->connection) room.Connect(i); }
        room.Talk();
        for (const auto& seat : room.seats) Require(seat->client.CurrentStage() != RoomClient::Stage::Ended && seat->Match().id == matches.Current().id, "everybody is still here");
    }
    Require(begun > 60 && ended > 20, "nothing happened: " + std::to_string(begun) + "/" + std::to_string(ended));
}

// 话太多、不合规则：只断开他的魔兽，不影响他在房间里。
void TestLimits() {
    Room room(3, "limits");
    auto& matches = room.host.Matches();
    const auto opening = room.Play(0, {0, 1, 2});
    matches.Opened(opening.id, 7);
    room.Talk();
    room.Say(1, std::string(200'000, 'a'));
    Require(room.Heard(1).size() == 200'000, "a burst is fine");
    room.now += 60'000;
    for (int i = 0; i < 30; ++i) { room.Say(1, std::string(60'000, 'b')); room.now += 1'000; }
    Require(room.Heard(1).size() == 1'800'000 && !room.seats[1]->words.Finished(), "sixty kilobytes a second is fine");
    for (int i = 0; i < 20; ++i) room.Say(1, std::string(60'000, 'c'));
    Require(room.Heard(1).ends_with("|") && room.seats[1]->words.Finished() && matches.Playing() && room.seats[1]->client.Matches().Able(), "too much at once");
    Require(room.Send(2, MatchPlayMessage{opening.id, {500, 9'999, false, "x"}}), "wrong numbers");
    room.Talk();
    Require(room.Heard(2) == "|" && room.seats[2]->words.Finished(), "only his game is cut");
    Require(room.Send(2, MatchPlayMessage{opening.id, {0, 0, false, "x"}}) && room.Send(2, MatchPlayMessage{opening.id + 1, {0, 0, false, "x"}}), "words after that");
    Require(!room.host.Received(room.seats[2]->connection, PackMessage(MatchPlayMessage{opening.id, {0, 0, false, std::string(20'000, 'x')}}), room.now), "one part is small");
    // 发起一局要房主花不少功夫：说一次顶很多句，接二连三地发起会被断开。
    {
        Room greedy(2, "greedy");
        int offers = 0;
        while (greedy.Send(1, greedy.Offer({1, 0}))) Require(++offers < 20, "he may offer for ever");
        Require(offers >= 3 && offers <= 6 && greedy.host.Members().size() == 2, "only a few at once");
        greedy.now += 10'000;
        Require(greedy.Send(1, greedy.Offer({1, 0})), "later he may offer again");
    }
    // 编辑器的话也不能说个不停：断开的只有他。过一会儿又可以说。
    int taken = 0;
    while (room.Send(2, ReportMatchMessage{opening.id, State::Unable, static_cast<std::uint8_t>(taken % 100)})) Require(++taken < 200, "he may go on for ever");
    Require(taken > 50 && room.Send(1, ReportMatchMessage{opening.id, State::Unable}), "only he is refused");
    room.now += 5'000;
    for (int i = 0; i < 40; ++i) Require(room.Send(2, WantMatchFileMessage{}), "later he may speak again");
    // 对方一直不收：攒够了就不等他。
    Room slow(2, "slow");
    const auto other = slow.Play(0, {0, 1});
    slow.host.Matches().Opened(other.id, 7);
    slow.Talk();
    slow.Cut(1);
    for (int i = 0; i < 5; ++i) slow.host.Matches().Said(other.id, slow.seats[1]->Id(), std::string(1'000'000, 'z'));
    slow.Talk();
    Require(slow.Heard(1) == "|", "nobody listens");
}

// 不合规则的提议；旧版的人；数字都有范围。
void TestRules() {
    Room room(3, "rules");
    const auto good = room.Offer({1, 2});
    const auto refused = [&](const auto& change) {
        auto offer = good;
        change(offer);
        room.now += 10'000; // 不是因为说得太勤
        return !room.Send(1, offer);
    };
    Require(refused([](auto& offer) { offer.terms.map.name = "../x.w3x"; }) && refused([](auto& offer) { offer.terms.map.name = "x.exe"; })
        && refused([](auto& offer) { offer.terms.map.sha256 = "abc"; }) && refused([](auto& offer) { offer.terms.map.size += kFileBlockBytes; }), "the map");
    Require(refused([](auto& offer) { offer.terms.table.seats[1].colour = 0; }) && refused([](auto& offer) { offer.terms.table.seats[1].race = 3; })
        && refused([](auto& offer) { offer.terms.table.layout = 2; }) && refused([](auto& offer) { offer.terms.table.seats.resize(13); })
        && refused([](auto& offer) { offer.terms.table.width = 0; }), "the table");
    Require(refused([](auto& offer) { offer.terms.players[1].seat = 0; }) && refused([](auto& offer) { offer.terms.players[1].seat = 3; })
        && refused([](auto& offer) { offer.terms.players[1].member = offer.terms.players[0].member; }) && refused([](auto& offer) { offer.terms.players.erase(offer.terms.players.begin()); })
        && refused([](auto& offer) { offer.terms.players[1].seat = 9; }) && refused([](auto& offer) { offer.signature.pop_back(); }) && refused([](auto& offer) { offer.blockSize = 0; }), "the people");
    Require(refused([](auto& offer) { offer.terms.extras.engine = static_cast<Services::MapTestExtras::Engine>(9); }) && refused([](auto& offer) { offer.terms.extras.files[0].name.clear(); })
        && refused([](auto& offer) { offer.terms.extras.files[0].name = "a\nb"; }) && refused([](auto& offer) { offer.terms.extras.files.resize(200, {"a.dll", 1}); })
        && refused([](auto& offer) { offer.terms.programs = {"a\nb"}; }) && refused([](auto& offer) { offer.terms.programs = {std::string(2'000, 'x')}; })
        && refused([](auto& offer) { offer.terms.programs.assign(65, "x.dll"); }) && refused([](auto& offer) { offer.terms.programs = {""}; }), "what goes into the game besides");
    Require(refused([](auto& offer) { offer.blockSize *= 2; offer.signature.resize(offer.signature.size() / 2); }), "blocks which no message can carry");
    Require(refused([](auto& offer) { offer.blockSize = 1'024; offer.signature.assign((offer.terms.map.size + 1'023) / 1'024 * 12, 'x'); }), "blocks so small that looking for them takes for ever");
    room.Talk();
    Require(room.seats[0]->Match().stage == Stage::None, "nothing was started");
    // 请了一个不在的人：直接标明来不了。
    auto offer = good;
    offer.terms.players[1].member = 60'000;
    room.seats[1]->client.Matches().Offer(offer);
    room.Talk();
    Require(room.seats[0]->Match().players[1].state == State::Unable, "nobody there");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Stop);
    room.Talk();
    // 旧版：不会一起测试。新的话一句都不对他说，他说的旧话照常。
    HelloMessage hello;
    hello.version = "0.8.0";
    hello.profile.name = "Old";
    room.host.Connected(90);
    Require(room.host.Received(90, PackMessage(hello), room.now), "hello");
    room.host.Decide(90, true, room.now);
    const auto old = room.host.Members().back().id;
    auto asked = room.Offer({1, 2});
    asked.terms.players.push_back({old, 2});
    room.seats[1]->client.Matches().Offer(asked);
    std::size_t messages = 0;
    for (int round = 0; round < 4; ++round) {
        for (auto& message : room.seats[1]->client.TakeOutgoing()) Require(room.host.Received(room.seats[1]->connection, message, room.now), "offer");
        for (const auto& out : room.host.TakeOutgoing()) {
            if (out.to == 90) { ++messages; Require(MessageType(*out.message) < RoomMessage::Match && MessageType(*out.message) != RoomMessage::Match, "an old editor hears a new word"); continue; }
            for (auto& seat : room.seats) if (seat->connection == out.to) room.Hear(*seat, *out.message);
        }
    }
    Require(messages > 3 && std::ranges::find(room.seats[1]->client.Matches().Invitable(), old) == room.seats[1]->client.Matches().Invitable().end()
        && room.seats[1]->Match().Find(old)->state == State::Unable, "he cannot be asked");
    // 旧版的房主：来宾一句新话也不说。
    RoomClient guest({"Guest", {}}, "0.8.1");
    guest.Connected();
    (void)guest.TakeOutgoing();
    WelcomeMessage welcome;
    welcome.member = 2;
    welcome.seat = 2;
    welcome.lineage = {{1, 0, 0}};
    Require(guest.Received(PackMessage(welcome)), "welcome");
    (void)guest.TakeOutgoing();
    guest.Matches().Offer(good);
    guest.Matches().Answer(true);
    guest.Matches().Report(State::Ready);
    guest.Matches().Act(ActMatchMessage::Action::Stop);
    Require(!guest.Matches().Able() && guest.TakeOutgoing().empty(), "an old host hears nothing new");
    // 版本号后面的标记。
    Require(VersionWithAbilities("0.8.1") == "0.8.1+match.names.heard.check" && HasAbility(VersionWithAbilities("0.8.1"), "match") && HasAbility(VersionWithAbilities("0.8.1"), "names") && HasAbility(VersionWithAbilities("0.8.1"), "heard") && HasAbility(VersionWithAbilities("0.8.1"), "check") && HasAbility("0.8.1+match", "match") && HasAbility("0.9+x.match.y", "match") && !HasAbility("0.8.1", "match")
        && !HasAbility("0.8.1+matches", "match") && !HasAbility("0.8.1+", "match") && !HasAbility("match", "match"), "marks");
    // 房主乱说：来宾不接受，更不会开游戏。
    Room other(2, "liar");
    auto& listener = other.seats[1]->client;
    other.Begin(0, {0, 1});
    MatchMessage state{other.seats[1]->Match(), {}};
    state.match.stage = Stage::Playing;
    Require(listener.Received(PackMessage(state)) && listener.Received(PackMessage(MatchGoMessage{state.match.id, 5, "x", 6})) && !listener.Matches().Go(), "no game without consent");
    listener.Matches().Answer(true);
    const auto changed = [&](const auto& change) { // 同意以后又改了
        auto other = state;
        change(other.match);
        return !listener.Received(PackMessage(other)) && listener.Matches().Current().map.sha256 == state.match.map.sha256;
    };
    Require(changed([](auto& match) { match.map.sha256 = std::string(64, 'b'); }) && changed([](auto& match) { match.table.seats[2].race = 2; })
        && changed([](auto& match) { match.players.pop_back(); }) && changed([](auto& match) { std::swap(match.players[0].seat, match.players[1].seat); }), "what was agreed to stays as it was");
    Require(changed([](auto& match) { match.programs.clear(); }) && changed([](auto& match) { match.extras.files[1].mark = 5; }) && changed([](auto& match) { match.extras.engine = Services::MapTestExtras::Engine::Own; }), "neither do the programs");
    Require(changed([](auto& match) { match.id += 1; match.starter = 60'000; }) && changed([](auto& match) { match.players[0].seat = 40; }), "nonsense");
    Require(listener.Matches().Agreed() && listener.Received(PackMessage(MatchGoMessage{state.match.id, 5, "x", 6})) && listener.Matches().Go(), "the match he agreed to");
    state.match.stage = Stage::Over;
    Require(listener.Received(PackMessage(state)), "over");
    state.match.stage = Stage::Asking;
    Require(listener.Received(PackMessage(state)) && listener.Matches().Current().stage == Stage::Over, "it does not begin again by itself");
    state.match.id += 1;
    state.match.map.sha256 = std::string(64, 'b');
    Require(listener.Received(PackMessage(state)) && !listener.Matches().Agreed() && !listener.Matches().Go() && listener.Received(PackMessage(MatchGoMessage{state.match.id, 5, "x", 6}))
        && !listener.Matches().Go(), "the next one asks again");
    MatchNewsMessage news{state.match.id, 0, {}, {}};
    news.rows.emplace_back().player = 77;
    Require(!listener.Received(PackMessage(news)), "news of nobody");
}

// 说给别人听的原因里，本机的路径只留文件名；换行、制表符这些写成什么样，都不会让任何人断开。
void TestReasons() {
    const auto same = [](std::string_view text, std::string_view want) { Require(MatchNote(text) == want, std::string(text) + " -> " + MatchNote(text)); };
    same("磁盘空间不够放下这张地图。", "磁盘空间不够放下这张地图。");
    same("打不开 E:\\某人的 地图\\新建文件夹\\test.w3x", "打不开 test.w3x");
    same("打不开 C:/Program Files (x86)/游戏/Game.dll\n再试一次", "打不开 Game.dll 再试一次");
    same("a\nb\tc\r\n" + std::string(1, '\0') + "d", "a b c   d");
    same("放不进 \\\\server\\share\\map.w3x：D:\\x\\y", "放不进 map.w3x：y");
    same("见 https://example.com/a，1/2，a:b", "见 https://example.com/a，1/2，a:b");
    same("D:\\", "");
    same("C:", "C:");
    Require(MatchNote(std::string(400, 'x') + std::string(200, '\n')) == std::string(400, 'x') + std::string(80, ' '), "a long one is cut");
    // 说明不经过 RoomClient 直接送来：房主那边照样收拾好，大家都收得下。
    Room room(3, "reasons");
    room.Begin(1, {1, 2});
    const auto id = room.seats[1]->Match().id;
    room.seats[2]->client.Matches().Answer(true);
    room.Talk();
    for (const std::string bad : {std::string("a\nb"), std::string("\t"), std::string("a\0b", 3), std::string("D:\\someone\\x.log\r\n"), std::string(9'000, '\n'), std::string(9'000, 'y')}) {
        Require(room.Send(2, ReportMatchMessage{id, State::Unable, 0, bad}), "a note is only text");
        room.Talk(); // 有谁收不下，这里就会说出来
        for (const auto& seat : room.seats) Require(seat->Match().Find(room.seats[2]->Id())->note == MatchNote(bad) && seat->client.CurrentStage() != RoomClient::Stage::Ended, "everybody reads it");
        Require(room.Send(2, AnswerMatchMessage{id, room.signature.sha256, true}), "he tries again");
        room.Talk();
    }
    room.host.Matches().NoFile(room.signature.sha256, "line one\nline two");
    room.Talk();
    for (const auto& seat : room.seats) Require(seat->Match().stage == Stage::Over && seat->Match().note == "line one line two" && seat->client.CurrentStage() != RoomClient::Stage::Ended, "how it ended");
    // 房主（被改过的编辑器）说明写得不对：来宾只是看到收拾过的，不断开。
    auto state = room.seats[2]->Match();
    state.note = "x\ny";
    state.players[1].note = std::string(2'000, '\t');
    Require(room.seats[2]->client.Received(PackMessage(MatchMessage{state, {}})) && room.seats[2]->Match().note == "x y" && room.seats[2]->Match().players[1].note == std::string(MatchPlayer::kMaximumNote, ' '), "a bad note from the host");
}
} // namespace

int main() {
    int failed = 0;
    for (const auto& [name, test] : {std::pair{"whole", TestWhole}, {"answers", TestAnswers}, {"connections", TestConnections}, {"waiting", TestWaiting}, {"lobby", TestLobby}, {"consent", TestConsent}, {"noise", TestNoise}, {"limits", TestLimits}, {"rules", TestRules}, {"reasons", TestReasons}}) {
        try { test(); std::cout << name << " ok\n"; }
        catch (const std::exception& error) { std::cerr << name << " FAILED: " << error.what() << '\n'; ++failed; }
    }
    return failed;
}
