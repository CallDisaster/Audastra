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
    // 不经过 RoomClient 直接对房主说。
    template <class T> [[nodiscard]] bool Send(std::size_t i, const T& message) { return host.Received(seats[i]->connection, PackMessage(message), now); }
    [[nodiscard]] OfferMatchMessage Offer(const std::vector<std::size_t>& people) const {
        OfferMatchMessage offer{{}, signature.blockSize, signature.EncodeBlocks()};
        auto& terms = offer.terms;
        terms.map = {"arena.w3x", signature.sha256, signature.size};
        terms.game.version = "1.27.1.7085";
        terms.check.size = static_cast<std::uint32_t>(signature.size);
        terms.table.layout = 3;
        terms.table.width = terms.table.height = 64;
        for (std::uint8_t i = 0; i < 4; ++i) terms.table.seats.push_back({i, static_cast<std::uint8_t>(i % 2), 1, i == 3});
        for (std::size_t i = 0; i < people.size(); ++i) terms.players.push_back({seats[people[i]]->Id(), static_cast<std::uint8_t>(i)});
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
    two.Report(State::Unable, 0, false, "disk full");
    room.Talk();
    two.Answer(true);
    room.Talk();
    Require(room.StateOf(1, 3) == State::Fetching && asked() == 1 && asked() == 0, "he tries again");
    room.Cut(2);
    room.Connect(2);
    room.Talk();
    Require(asked() == 1 && asked() == 0, "a new connection");
    // 没被请的人要不到地图；没答应的要等答应了才给。
    Require(room.Send(3, WantMatchFileMessage{}) && room.host.TakeOutgoing().empty() && room.Send(0, WantMatchFileMessage{}) && room.host.TakeOutgoing().empty(), "a stranger gets no map");
    two.Report(State::Fetching, 40);
    room.Talk();
    Require(room.seats[1]->Match().Find(room.seats[2]->Id())->percent == 40, "how far he is");
    two.Report(State::Ready, 100, true);
    room.seats[1]->client.Matches().Report(State::Ready, 100);
    room.Talk();
    Require(room.seats[3]->Match().Find(room.seats[2]->Id())->differs && !matches.TakeOpening(), "the host has not answered yet");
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
    matches.Told(id, {{News::Kind::Playing, Match::GameHost::kNobody, 0, 0, {}}, apart}, {10, 9, 1});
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
    two.Report(State::Unable, 0, false, std::string(280, 'x') + std::string(20, '\xe4') + "tail");
    room.Talk();
    Require(room.StateOf(2) == State::Unable && room.seats[1]->Match().Find(room.seats[2]->Id())->note.size() <= MatchPlayer::kMaximumNote, "he cannot");
    two.Answer(true);
    two.Report(State::Ready, 100);
    room.Talk();
    Require(room.StateOf(2) == State::Ready && !matches.TakeOpening(), "he can now");
    // 只有发起的人和房主能说开始、结束。
    two.Act(ActMatchMessage::Action::Start);
    two.Act(ActMatchMessage::Action::Stop);
    room.Talk();
    Require(room.seats[0]->Match().stage == Stage::Asking && !matches.TakeOpening(), "not his to start");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Start);
    room.Talk();
    const auto opening = matches.TakeOpening();
    Require(opening && opening->game.seats == std::vector<std::size_t>{0, 1} && room.StateOf(3) == State::Missed && room.StateOf(2) == State::Playing, "start without him");
    // 开打以后：再说开始是告诉主机别等了；游戏没打开的人说一声；没答应的不会收到开始。
    matches.Opened(id, 1);
    two.Report(State::Unable, 0, false, "no game");
    room.seats[1]->client.Matches().Act(ActMatchMessage::Action::Start);
    room.Talk();
    Require(room.StateOf(2) == State::Unable && matches.TakeStart() && !matches.TakeStart() && !three.Go(), "after the start");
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
    two.Report(State::Unable, 0, false, "disk full");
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
    room.seats[2]->client.Matches().Report(State::Ready, 100, true);
    room.Connect(2);
    room.Talk();
    Require(room.StateOf(2) == State::Ready && room.seats[1]->Match().Find(room.seats[2]->Id())->differs, "said again");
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
    // 换了房主：新房主不知道有这一局。
    room.Begin(2, {2, 0});
    MatchMessage fresh;
    fresh.able = {room.seats[2]->Id()};
    Require(room.seats[2]->client.Received(PackMessage(fresh)) && room.seats[2]->Match().stage == Stage::Over && room.seats[2]->Match().ending == Ending::Failed
        && !room.seats[2]->Match().note.empty() && room.seats[2]->client.Matches().Invitable().size() == 1, "another host");
}

// 话太多、不合规则：只断开他的魔兽，不影响他在房间里。开打以后地图先不传。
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
    Require(refused([](auto& offer) { offer.blockSize *= 2; offer.signature.resize(offer.signature.size() / 2); }), "blocks which no message can carry");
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
    Require(VersionWithAbilities("0.8.1") == "0.8.1+match" && HasAbility("0.8.1+match", "match") && HasAbility("0.9+x.match.y", "match") && !HasAbility("0.8.1", "match")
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
        Require(room.Send(2, ReportMatchMessage{id, State::Unable, 0, false, bad}), "a note is only text");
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
    for (const auto& [name, test] : {std::pair{"whole", TestWhole}, {"answers", TestAnswers}, {"connections", TestConnections}, {"limits", TestLimits}, {"rules", TestRules}, {"reasons", TestReasons}}) {
        try { test(); std::cout << name << " ok\n"; }
        catch (const std::exception& error) { std::cerr << name << " FAILED: " << error.what() << '\n'; ++failed; }
    }
    return failed;
}
