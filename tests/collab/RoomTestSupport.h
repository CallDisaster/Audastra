#pragma once

#include "CollabTestSupport.h"
#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Collab/RoomHost.h"
#include "War3MapCore/Hash.h"

#include <chrono>
#include <deque>
#include <iostream>
#include <sstream>

// 房间规则的测试共用：一屋子模拟的编辑器。
namespace CollabTest {

// 房主不接受的消息里到底是哪一条。
inline std::string Why(const std::string& message) {
    std::string text = "message " + std::to_string(static_cast<int>(static_cast<unsigned char>(message[0])));
    if (const auto submit = UnpackMessage<SubmitMessage>(message))
        for (const auto& write : submit->change.writes)
            if (!ReadableItem(write.key, write.value)) text += " item kind " + std::to_string(static_cast<int>(write.key.kind)) + " id " + std::to_string(ItemStableId(write.key)) + (write.value ? " bytes " + Visible(*write.value) : " removed");
    return text;
}
inline RoomId NewRoom() { RoomId id{}; FillRandom(id.data(), id.size()); return id; }
inline RoomSecret NewSecret() { RoomSecret secret{}; FillRandom(secret.data(), secret.size()); return secret; }
inline std::string ReadAll(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    std::stringstream text;
    text << input.rdbuf();
    return text.str();
}

// ---- 整个房间：房主、来宾、加密连接、断线、中途加入、中途存盘 ----
struct MapBytes { std::vector<std::byte> wtg, wct; std::string units; };
inline void SaveMap(const std::filesystem::path& file, const Peer& peer, const UiCatalog& catalog, const std::string& resources) {
    const auto triggers = WtgWctCodec{}.Serialize(peer.document, catalog);
    Require(triggers.Succeeded(), "save triggers: " + Reason(triggers.diagnostics));
    const auto units = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Serialize(*peer.units);
    Require(units.Succeeded(), "save units");
    ItemWriter out;
    out.Text({reinterpret_cast<const char*>(triggers.value->wtg.data()), triggers.value->wtg.size()});
    out.Text({reinterpret_cast<const char*>(triggers.value->wct.data()), triggers.value->wct.size()});
    out.Text({reinterpret_cast<const char*>(units.value->data()), units.value->size()});
    out.Text(resources);
    CollabTest::Write(file, out.Take());
}
inline MapBytes LoadMap(const std::filesystem::path& file) {
    const auto text = ReadAll(file);
    ItemReader in(text);
    const auto bytes = [&] { const auto part = std::as_bytes(std::span(in.Text())); return std::vector<std::byte>(part.begin(), part.end()); };
    MapBytes map;
    map.wtg = bytes(); map.wct = bytes(); map.units = std::string(in.Text());
    (void)in.Text();
    Require(in.Finished(), "map file");
    return map;
}

// 房间给的座位号：新建的东西按它分段编号。
inline void UseSeat(Peer& peer, const WelcomeMessage& place) {
    peer.source.UseSeat(static_cast<std::uint16_t>(place.member));
    peer.map.UseCreationNumbers({static_cast<std::int32_t>(kMaximumRoomMembers), static_cast<std::int32_t>(place.seat % kMaximumRoomMembers)});
}
inline std::unique_ptr<Peer> OpenPeer(const std::filesystem::path& file, const UiCatalog& catalog, unsigned seed) {
    const auto map = LoadMap(file);
    auto parsed = WtgWctCodec{}.Parse(map.wtg, map.wct, catalog);
    Require(parsed.Succeeded(), "joiner reads the map");
    auto peer = std::make_unique<Peer>(std::move(*parsed.value), catalog, seed);
    peer->units = ParseUnits(map.units);
    return peer;
}
inline void Join(Peer& peer, RoomClient& client, const std::string& sha) {
    UseSeat(peer, client.Room());
    client.MapReady(peer.workspace, sha, [&peer](const std::string& identities) -> Result<std::map<ItemKey, ItemValue>> {
        const auto table = TriggerIdentityTable::Decode(identities);
        if (!table) return Result<std::map<ItemKey, ItemValue>>::Failure("Collab", "TABLE", "table");
        if (const auto applied = ApplyIdentityTable(peer.document, *table); !applied.Succeeded()) return {std::nullopt, applied.diagnostics};
        peer.source.UseOrders(*table);
        return peer.workspace.Capture();
    });
}

struct RoomRun {
    const Library& library;
    std::mt19937 random;
    std::filesystem::path root;
    std::string resources;
    RoomHost host{"room-key", "test"};
    RoomHost::Base base; // 房间现在用的那份地图
    struct Wire {
        SecureChannel guest, host;
        std::string toHost, toGuest;
        bool closing = false;
        Wire(const RoomId& room, const RoomSecret& secret) : guest(SecureChannel::Role::Guest, room, secret), host(SecureChannel::Role::Host, room, secret) {}
    };
    struct Seat {
        std::string name;
        std::unique_ptr<Peer> peer;
        std::unique_ptr<RoomClient> client;
        std::unique_ptr<Wire> wire;
        std::unique_ptr<MapDownload> download;
        std::filesystem::path file;
        RoomHost::Connection connection = 0;
        std::size_t joinAt = 0, edits = 0;
        std::deque<std::shared_ptr<const std::string>> loopback; // 房主自己
        std::vector<std::string> fromOwn;
    };
    std::vector<Seat> seats;
    std::vector<ChatEntry> history;
    const RoomId room = NewRoom();
    const RoomSecret secret = NewSecret();
    RoomHost::Connection nextConnection = 1;
    std::vector<std::string> spoken; // 大家说过的话，断着线说的也算
    bool reopened = false;
    bool checks = true, spoiled = false; // checks：房主不时核对大家的内容；spoiled：有一台的内容被测试改坏了
    std::size_t astray = 0;              // 进来以后又重新对照的次数：没有改坏过的话，一次也不该有
    std::size_t saves = 0, disconnects = 0, moves = 0, resumed = 0, compared = 0, healed = 0, notices = 0, reused = 0, downloaded = 0;

    RoomRun(const Library& source, unsigned seed, std::size_t members) : library(source), random(seed), root(source.root / ("room" + std::to_string(seed))) {
        resources.resize(400'000);
        for (auto& byte : resources) byte = static_cast<char>(random());
        for (std::size_t i = 0; i < members; ++i) {
            auto& seat = seats.emplace_back();
            seat.name = "member " + std::to_string(i);
            seat.joinAt = i * 120;
            seat.client = std::make_unique<RoomClient>(MemberProfile{seat.name, "picture"}, "test");
        }
        auto& own = seats.front();
        own.peer = std::make_unique<Peer>(StartDocument(library.catalog, seed % 2 == 0), library.catalog, seed * 77);
        own.peer->workspace.SetKeeper(true);
        own.peer->ground.SetKeeper(true);
        OpenRoom();
    }
    void OpenRoom() {
        auto& own = seats.front();
        const auto items = own.peer->workspace.Capture();
        Require(items.Succeeded(), "host capture: " + Reason(items.diagnostics));
        own.file = Save(own);
        host.Open(*items.value, base = Base(own), {std::move(history), {}, {}, 1 + random() % 60'000});
        own.connection = nextConnection++;
        host.Connected(own.connection, true);
        own.client->Connected();
        for (int round = 0; round < 6; ++round) { // 房主自己当场进房间
            for (auto& message : own.client->TakeOutgoing()) Require(host.Received(own.connection, message, 0), "own first " + Why(message));
            for (auto& out : host.TakeOutgoing()) Require(own.client->Received(*out.message), "own reply");
            if (own.client->CurrentStage() == RoomClient::Stage::Opening)
                own.client->MapReady(own.peer->workspace, host.Members().empty() ? "" : Sha(own.file), [items](const std::string&) { return items; });
        }
        Require(own.client->CurrentStage() == RoomClient::Stage::Live && !own.peer->workspace.State().HasIncoming(), "the host is in its own room");
        UseSeat(*own.peer, own.client->Room());
    }
    // 房主的编辑器关掉又重开：账本、成员、版本号都从头来。来宾那边没有退出，只是断了线。
    void Reopen() {
        for (auto& seat : seats) if (seat.wire) Cut(seat, false, 0);
        history = host.Chat();
        reopened = true;
        host = RoomHost("room-key", "test");
        auto& own = seats.front();
        own.client = std::make_unique<RoomClient>(MemberProfile{own.name, "picture"}, "test");
        own.peer->steps.clear();
        OpenRoom();
    }
    static std::string Sha(const std::filesystem::path& file) { const auto hash = Sha256File(file); Require(hash.Succeeded(), "hash"); return *hash.value; }
    std::filesystem::path Save(Seat& seat) {
        const auto file = root / ("host" + std::to_string(saves++) + ".map");
        SaveMap(file, *seat.peer, library.catalog, resources);
        return file;
    }
    RoomHost::Base Base(Seat& seat) {
        return {{"map.w3x", Sha(seat.file), std::filesystem::file_size(seat.file)}, seat.file, seat.peer->source.Binding().IdentityTable(seat.peer->document).Encode()};
    }
    void Connect(Seat& seat) {
        seat.wire = std::make_unique<Wire>(room, secret);
        seat.connection = nextConnection++;
        host.Connected(seat.connection);
        seat.client->Connected();
    }
    void Cut(Seat& seat, bool noticed, std::int64_t now) {
        if (noticed) host.Disconnected(seat.connection, now);
        seat.wire.reset();
        seat.client->Disconnected();
        ++disconnects;
    }
    // 换一条路连过来：房主那边旧的还在，过一会儿才发现断了。
    void Move(Seat& seat, std::int64_t now) {
        const auto old = seat.connection;
        const auto said = host.Chat().size();
        const bool inside = host.Admitted(old);
        const bool resting = seat.client->CanFlush(); // 上一次还没接稳就又换一条，按断线重连来
        seat.wire = std::make_unique<Wire>(room, secret);
        seat.connection = nextConnection++;
        host.Connected(seat.connection);
        seat.client->Moved();
        if (random() % 2) { // 那边先认出他来
            for (auto& message : seat.client->TakeOutgoing()) Require(host.Received(seat.connection, message, now), "hello on the new way");
            Require(!inside || host.Chat().size() == said, "nobody says that somebody left");
        }
        if (inside) host.Disconnected(old, now);
        Require(!resting || seat.client->CurrentStage() == RoomClient::Stage::Live, "moving is not seen");
        ++moves;
    }
    void OpenMap(Seat& seat, const std::string& sha) {
        seat.peer = OpenPeer(seat.file, library.catalog, random());
        Join(*seat.peer, *seat.client, sha);
    }
    [[nodiscard]] bool Hears(Seat& seat, const std::string& message) {
        const bool live = seat.client->CurrentStage() == RoomClient::Stage::Live, fine = seat.client->Received(message);
        if (!live || seat.client->CurrentStage() != RoomClient::Stage::Comparing || MessageType(message) == RoomMessage::Welcome) return fine;
        Require(spoiled, seat.name + " has strayed from the room" + Strays(host.Ledger(), seat.peer->workspace.State()));
        ++astray;
        return fine;
    }
    void Guest(Seat& seat, const std::string& message) {
        const auto type = MessageType(message);
        if (type == RoomMessage::FileInfo || type == RoomMessage::FileData) {
            if (!seat.download) return;
            auto step = seat.download->Received(message);
            Require(step.failed.empty(), "download: " + Reason(step.failed));
            if (type == RoomMessage::FileInfo) { reused += seat.download->ReusedBytes(); downloaded += seat.download->MissingBytes(); }
            for (auto& reply : step.send) Require(seat.wire->guest.Send(reply), "want blocks");
            if (step.done) {
                const auto sha = seat.download->Map().sha256;
                seat.download.reset();
                OpenMap(seat, sha);
            }
            return;
        }
        Require(Hears(seat, message), seat.name + " accepts message " + std::to_string(static_cast<int>(*type)));
        const auto news = seat.client->TakeNews();
        if (news.stage && seat.client->CurrentStage() == RoomClient::Stage::Opening) {
            if (!seat.download) {
                seat.peer.reset();
                const auto old = seat.file;
                seat.file = root / (seat.name + "-" + std::to_string(random()) + ".map");
                seat.download = std::make_unique<MapDownload>(seat.file, old.empty() ? seats.front().file.parent_path() / "host0.map" : old);
            }
            Require(seat.wire->guest.Send(seat.download->Request()), "want file");
        }
        if (type == RoomMessage::Welcome) {
            ++(seat.client->Room().resumed ? resumed : compared);
            if (seat.peer) UseSeat(*seat.peer, seat.client->Room()); // 房间重开过时成员号换了
        }
        if (type == RoomMessage::Stale && seat.client->CurrentStage() == RoomClient::Stage::Comparing) ++healed;
    }
    void Step(Seat& seat, std::size_t editsEach, std::size_t step, bool calm) {
        const auto now = static_cast<std::int64_t>(step);
        const bool own = &seat == &seats.front();
        if (!own) {
            if (!seat.wire) { if (step >= seat.joinAt && (calm || random() % 30 == 0)) Connect(seat); return; }
            if (!calm && random() % 900 == 0) return Cut(seat, random() % 2 != 0, now);
            if (!calm && random() % 900 == 0) return Move(seat, now);
            for (auto& message : seat.client->TakeOutgoing()) Require(seat.wire->guest.Send(message), "client message fits");
            seat.wire->toHost += seat.wire->guest.TakeOutput();
        } else for (auto& message : seat.client->TakeOutgoing()) Require(host.Received(seat.connection, message, now), "own " + Why(message));
        if (own && checks && step % 16 == 0) host.Check(now, 0);
        const bool live = seat.client->CurrentStage() == RoomClient::Stage::Live;
        const bool entered = live || seat.client->CurrentStage() == RoomClient::Stage::Lost;
        switch (random() % 8) {
        case 0: case 1:
            if (entered && seat.edits < editsEach && !calm) { ++seat.edits; seat.peer->EditOrUndo(library.catalog); }
            break;
        case 2: case 3:
            if (live) { (void)seat.client->TakeBack(); (void)seat.client->Flush("edit", now); }
            break;
        case 4:
            if (live && seat.peer->workspace.HasIncoming()) {
                const auto outcome = seat.peer->workspace.Integrate();
                RequireWritten(*seat.peer, outcome);
                notices += outcome.notices.size();
            }
            break;
        case 5:
            if (!calm && random() % 40 == 0) {
                spoken.push_back(seat.name + " says " + std::to_string(spoken.size()));
                seat.client->Say({false, std::string(kRoomChannels[random() % 5]), spoken.back(), {}});
            }
            if (live && random() % 20 == 0) seat.client->SetPresence(random() % 4 == 0, {{"triggers", "trigger", {}, std::to_string(random() % 50)}, 1, false, {}, {}, "work"});
            break;
        case 6:
            if (own && !calm && random() % 300 == 0 && seat.peer->MaySave(library.catalog)) { // 房主存盘；有时指纹要过一会儿才算好
                seat.file = Save(seat);
                auto signature = SignFile(seat.file);
                Require(signature.Succeeded(), "sign");
                host.SetBase(base = Base(seat), std::make_shared<const FileSignature>(std::move(*signature.value)));
            }
            break;
        default: break;
        }
        if (own) return;
        auto& wire = *seat.wire;
        const auto take = [&](std::string& bytes) {
            const auto size = (std::min<std::size_t>)(bytes.size(), 1 + random() % (random() % 3 ? 200'000 : 300));
            auto part = bytes.substr(0, size);
            bytes.erase(0, size);
            return part;
        };
        std::vector<std::string> messages;
        Require(wire.host.Receive(take(wire.toHost), messages), "host channel");
        wire.toGuest += wire.host.TakeOutput(); // 握手的回包
        for (const auto& message : messages) Require(host.Received(seat.connection, message, now), "host accepts message " + std::to_string(static_cast<int>(message[0])));
        while (wire.toGuest.size() < 200'000) {
            const auto data = host.NextFileData(seat.connection);
            if (!data) break;
            Require(wire.host.Send(*data->message, data->compress), "file data");
            wire.toGuest += wire.host.TakeOutput();
        }
        messages.clear();
        Require(wire.guest.Receive(take(wire.toGuest), messages), "guest channel");
        for (const auto& message : messages) { Guest(seat, message); if (!seat.wire) return; }
    }
    void Deliver(std::int64_t now) {
        for (const auto& request : host.TakeRequests()) host.Decide(request.connection, true, now);
        for (const auto& out : host.TakeOutgoing()) {
            const auto seat = std::ranges::find(seats, out.to, &Seat::connection);
            if (seat == seats.end()) continue; // 已经断开、换了新连接
            if (seat == seats.begin()) { Require(Hears(*seat, *out.message), "own reply"); continue; }
            if (!seat->wire) continue;
            Require(seat->wire->host.Send(*out.message, out.compress), "host message fits");
            seat->wire->toGuest += seat->wire->host.TakeOutput();
        }
        (void)host.TakeDropped();
    }
    std::string State() const {
        std::string text = " sequence " + std::to_string(host.Ledger().Sequence());
        for (const auto& seat : seats) {
            text += "\n  " + seat.name + " stage " + std::to_string(static_cast<int>(seat.client->CurrentStage())) + " edits " + std::to_string(seat.edits);
            if (seat.wire) text += " wire " + std::to_string(seat.wire->toHost.size()) + "/" + std::to_string(seat.wire->toGuest.size());
            if (seat.peer) {
                const auto& state = seat.peer->workspace.State();
                text += " at " + std::to_string(state.Sequence()) + (state.HasUnsent() ? " unsent" : "") + (state.Waiting() ? " waiting" : "");
                for (const auto& item : state.IncomingItems()) text += " incoming " + std::to_string(static_cast<int>(item.key.kind));
                for (const auto& [key, entry] : state.Items())
                    if (!SameValue(entry.doc, entry.base)) text += "\n    own kind " + std::to_string(static_cast<int>(key.kind)) + "\n    base " + (entry.base ? Visible(*entry.base) : "none") + "\n    doc  " + (entry.doc ? Visible(*entry.doc) : "none");
            }
        }
        return text;
    }
    void Run(std::size_t editsEach) {
        std::size_t quiet = 0;
        const auto done = [&](const Seat& seat) { return seat.edits >= editsEach; };
        for (std::size_t step = 0; quiet < 60 * seats.size(); ++step) {
            if (step >= editsEach * seats.size() * 400 + 400'000) Require(false, "the room settles:" + State());
            const bool calm = std::ranges::all_of(seats, done);
            auto& seat = seats[random() % seats.size()];
            Step(seat, editsEach, step, calm);
            Deliver(static_cast<std::int64_t>(step));
            const bool idle = calm && std::ranges::all_of(seats, [&](const Seat& item) {
                return item.client->CurrentStage() == RoomClient::Stage::Live && !item.peer->workspace.State().HasUnsent() && !item.peer->workspace.State().HasIncoming()
                    && (!item.wire || (item.wire->toHost.empty() && item.wire->toGuest.empty()));
            });
            quiet = idle ? quiet + 1 : 0;
        }
        for (const auto& text : spoken) {
            const auto times = std::ranges::count(host.Chat(), text, &ChatEntry::text);
            Require(times == 1 || (reopened && times == 2), "said once, heard once: " + text + ", " + std::to_string(times)); // 房主重开时忘了收到过哪些
        }
        auto& first = seats.front();
        const auto expected = Fingerprint(first.peer->document, first.peer->workspace.State().Items());
        for (auto& seat : seats) {
            if (Fingerprint(seat.peer->document, seat.peer->workspace.State().Items()) != expected)
                Require(false, seat.name + " ends identical:" + Difference(first.peer->document, first.peer->workspace.State().Items(),
                    seat.peer->document, seat.peer->workspace.State().Items()));
            Require(seat.client->Members().size() >= seats.size() && seat.client->Chat().size() == host.Chat().size(), "members and chat agree");
            const auto valid = WtgWctCodec{}.Validate(seat.peer->document, library.catalog);
            Require(valid.Succeeded(), seat.name + " final document is valid: " + Reason(valid.diagnostics));
            RequireNamesResolve(seat.peer->document, seat.name);
            std::size_t present = 0;
            for (const auto& [key, entry] : host.Ledger().Items()) {
                const auto found = seat.peer->workspace.State().Items().find(key);
                Require(found != seat.peer->workspace.State().Items().end() ? SameValue(found->second.doc, entry.value) : !entry.value, "documents match the room");
                present += entry.value != nullptr;
            }
            const auto units = std::ranges::count_if(host.Ledger().Items(), [](const auto& item) { return item.first.kind == ItemKind::Object && item.second.value; });
            Require(static_cast<std::size_t>(units) == seat.peer->units->Objects().size(), "unit counts agree");
        }
        std::cout << "room: members " << seats.size() << " edits " << editsEach * seats.size() << " changes " << host.Ledger().Sequence() - 1 << " disconnects " << disconnects << " moves " << moves
                  << " resumed " << resumed << " compared " << compared << " saves " << saves << " notices " << notices << " chat " << host.Chat().size()
                  << " reused/downloaded " << reused / 1024 << '/' << downloaded / 1024 << " KB\n";
    }
};

} // namespace CollabTest
