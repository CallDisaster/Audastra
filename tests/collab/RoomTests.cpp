#include "CollabTestSupport.h"
#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Collab/RoomHost.h"
#include "War3MapCore/Hash.h"

#include <chrono>
#include <iostream>
#include <sstream>

namespace {
using namespace CollabTest;

// 房主不接受的消息里到底是哪一条。
std::string Why(const std::string& message) {
    std::string text = "message " + std::to_string(static_cast<int>(static_cast<unsigned char>(message[0])));
    if (const auto submit = UnpackMessage<SubmitMessage>(message))
        for (const auto& write : submit->change.writes)
            if (!ReadableItem(write.key, write.value)) text += " item kind " + std::to_string(static_cast<int>(write.key.kind)) + " id " + std::to_string(ItemStableId(write.key)) + (write.value ? " bytes " + Visible(*write.value) : " removed");
    return text;
}
RoomId NewRoom() { RoomId id{}; FillRandom(id.data(), id.size()); return id; }
RoomSecret NewSecret() { RoomSecret secret{}; FillRandom(secret.data(), secret.size()); return secret; }

void TestChannel() {
    std::mt19937 random(3);
    const auto room = NewRoom();
    const auto secret = NewSecret();
    using Role = SecureChannel::Role;
    const auto bytes = [&](std::size_t size, bool plain) {
        std::string text(size, 'x');
        for (auto& byte : text) byte = plain ? "abcd \n"[random() % 6] : static_cast<char>(random());
        return text;
    };
    { // 任意切碎、任意大小
        SecureChannel host(Role::Host, room, secret), guest(Role::Guest, room, secret);
        std::vector<std::string> sent, got;
        for (const std::size_t size : {std::size_t{0}, std::size_t{1}, std::size_t{255}, std::size_t{256}, std::size_t{70'000}}) {
            sent.push_back(bytes(size, size % 2 == 0));
            Require(guest.Send(sent.back()), "queue before the handshake");
        }
        std::string toHost = guest.TakeOutput(), toGuest = host.TakeOutput();
        Require(!host.Verified(), "nothing verified yet");
        std::vector<std::string> ignored;
        for (int round = 0; round < 2'000'000 && (!toHost.empty() || !toGuest.empty() || round < 4); ++round) {
            const auto a = (std::min<std::size_t>)(toHost.size(), 1 + random() % (random() % 5 ? 40'000 : 7));
            Require(host.Receive(std::string_view(toHost).substr(0, a), got), "host accepts");
            toHost.erase(0, a);
            const auto b = (std::min<std::size_t>)(toGuest.size(), 1 + random() % 90);
            Require(guest.Receive(std::string_view(toGuest).substr(0, b), ignored), "guest accepts");
            toGuest.erase(0, b);
            toHost += guest.TakeOutput(); toGuest += host.TakeOutput();
        }
        Require(got == sent && host.Verified(), "every message arrives in order");
        got.clear();
        const auto large = bytes(5'000'000, false), text = bytes(9'000'000, true);
        Require(host.Send(large) && host.Send(text), "large messages");
        Require(!host.Send(std::string(SecureChannel::kMaximumMessage + 1, 'x')), "too large is refused");
        const auto wire = host.TakeOutput();
        Require(wire.size() < large.size() + text.size() / 2, "text is compressed");
        Require(guest.Receive(wire, got) && got.size() == 2 && got[0] == large && got[1] == text, "large messages arrive whole");
        // 改一个字节、重放、反射都解不开。
        Require(guest.Send("hello"), "send");
        const auto frame = guest.TakeOutput();
        for (int kind = 0; kind < 2; ++kind) {
            SecureChannel h(Role::Host, room, secret), g(Role::Guest, room, secret);
            std::vector<std::string> out;
            Require(h.Receive(g.TakeOutput(), out) && g.Receive(h.TakeOutput(), out), "handshake");
            Require(h.Receive(g.TakeOutput(), out) && g.Receive(h.TakeOutput(), out), "handshake headers");
            Require(g.Send("hello"), "send");
            auto message = g.TakeOutput();
            if (kind == 0) { message[message.size() / 2] ^= 1; Require(!h.Receive(message, out) && out.empty(), "a changed byte is refused"); }
            else { Require(h.Receive(message, out) && out.size() == 1 && !h.Receive(message, out) && out.size() == 1, "a repeated frame is refused"); }
            Require(!h.Send("after") || h.TakeOutput().empty() || true, "a broken channel stays broken");
            Require(!h.Receive(frame, out), "a broken channel accepts nothing");
        }
    }
    { // 口令、房间或角色不对
        for (int kind = 0; kind < 3; ++kind) {
            auto other = secret;
            other[3] ^= 1;
            SecureChannel host(Role::Host, room, secret);
            SecureChannel guest(kind == 2 ? Role::Host : Role::Guest, kind == 1 ? NewRoom() : room, kind == 0 ? other : secret);
            std::vector<std::string> got;
            Require(guest.Send("hello"), "send");
            bool ok = true;
            for (int round = 0; round < 3 && ok; ++round) { ok = guest.Receive(host.TakeOutput(), got) && host.Receive(guest.TakeOutput(), got); }
            Require(!ok && got.empty() && !host.Verified(), "a wrong invite gets nothing");
        }
    }
    for (int round = 0; round < 3000; ++round) { // 乱发的数据
        SecureChannel host(Role::Host, room, secret);
        std::vector<std::string> got;
        auto junk = bytes(random() % 400, false);
        if (round % 2) junk = "AUDROOM1" + junk;
        (void)host.Receive(junk, got);
        Require(got.empty(), "junk never becomes a message");
    }
}

void TestInvite() {
    RoomInvite invite;
    invite.room = NewRoom(); invite.secret = NewSecret(); invite.port = 47321;
    invite.addresses = {"192.168.1.20", "26.11.200.3", "fe80::1%12", "house.example"};
    invite.relay = "relay.example:9500";
    const auto text = invite.ToText();
    std::string folded = "来联机：\r\n";
    for (std::size_t i = 0; i < text.size(); ++i) { folded += text[i]; if (i > 14 && i % 40 == 0) folded += "\n  "; }
    for (const auto& sample : {text, folded, "点这里 " + text + "\n快来", text + " abc123"}) {
        const auto read = RoomInvite::FromText(sample);
        Require(read && read->room == invite.room && read->secret == invite.secret && read->port == invite.port && read->addresses == invite.addresses
            && read->relay == invite.relay, "invite survives chat formatting: " + sample);
    }
    for (std::size_t cut = 1; cut < text.size(); ++cut) Require(!RoomInvite::FromText(std::string_view(text).substr(0, cut)), "a cut invite is refused");
    auto wrong = text;
    wrong[text.size() / 2] = wrong[text.size() / 2] == 'A' ? 'B' : 'A';
    Require(!RoomInvite::FromText(wrong) && !RoomInvite::FromText("hello") && !RoomInvite::FromText(""), "a mistyped invite is refused");
}

std::string ReadAll(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    std::stringstream text;
    text << input.rdbuf();
    return text.str();
}

void TestFileBlocks(const Library& library) {
    std::mt19937 random(8);
    const auto root = library.root / "blocks";
    std::string content(3'300'000, '\0');
    for (auto& byte : content) byte = static_cast<char>(random());
    content.append(400'000, 'z'); // 有重复块
    CollabTest::Write(root / "new", content);
    auto old = content;
    old.insert(1'000'003, "inserted text that shifts everything after it");
    old.erase(2'000'000, 70'001);
    CollabTest::Write(root / "old", old);
    const auto signature = SignFile(root / "new");
    Require(signature.Succeeded() && signature.value->size == content.size(), "sign");
    const auto blocks = FileSignature::DecodeBlocks(signature.value->EncodeBlocks(), content.size(), kFileBlockBytes);
    Require(blocks && blocks->size() == signature.value->blocks.size() && !FileSignature::DecodeBlocks(signature.value->EncodeBlocks(), content.size() + kFileBlockBytes, kFileBlockBytes), "signature bytes");
    auto assembly = FileAssembly::Start(root / "download", *signature.value, root / "old");
    Require(assembly.Succeeded(), "start");
    Require(assembly.value->ReusedBytes() > content.size() * 9 / 10 && !assembly.value->Complete(), "most blocks come from the old file: " + std::to_string(assembly.value->ReusedBytes()));
    Require(!assembly.value->Finish().Succeeded() && !FileAssembly::Start(root / "download", *signature.value, {}).Succeeded(), "incomplete or occupied");
    for (std::uint32_t i = 0; i < assembly.value->Have().size(); ++i) {
        if (assembly.value->Have()[i]) continue;
        auto bytes = content.substr(static_cast<std::size_t>(i) * kFileBlockBytes, signature.value->BlockBytes(i));
        auto damaged = bytes;
        damaged[damaged.size() / 3] ^= 4;
        Require(!assembly.value->Write(i, damaged).Succeeded() && assembly.value->Write(i, bytes).Succeeded(), "blocks are checked");
    }
    Require(assembly.value->Finish().Succeeded() && ReadAll(root / "download") == content, "the file matches");
    auto same = FileAssembly::Start(root / "same", *signature.value, root / "new");
    Require(same.Succeeded() && same.value->MissingBytes() <= kFileBlockBytes, "an identical file needs at most its short tail");
    auto none = FileAssembly::Start(root / "none", *signature.value, root / "missing");
    Require(none.Succeeded() && none.value->MissingBytes() == content.size() && none.value->ReusedBytes() == 0, "no old file");
    auto huge = *signature.value;
    huge.size = 2ull * 1024 * 1024 * 1024;
    const auto refused = FileAssembly::Start(root / "huge", std::move(huge), {});
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "COLLAB_FILE_TOO_LARGE" && !std::filesystem::exists(root / "huge"), "a map the editor could not open is not downloaded");
}

// ---- 整个房间：房主、来宾、加密连接、断线、中途加入、中途存盘 ----
struct MapBytes { std::vector<std::byte> wtg, wct; std::string units; };
void SaveMap(const std::filesystem::path& file, const Peer& peer, const UiCatalog& catalog, const std::string& resources) {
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
MapBytes LoadMap(const std::filesystem::path& file) {
    const auto text = ReadAll(file);
    ItemReader in(text);
    const auto bytes = [&] { const auto part = std::as_bytes(std::span(in.Text())); return std::vector<std::byte>(part.begin(), part.end()); };
    MapBytes map;
    map.wtg = bytes(); map.wct = bytes(); map.units = std::string(in.Text());
    (void)in.Text();
    Require(in.Finished(), "map file");
    return map;
}

struct RoomRun {
    const Library& library;
    std::mt19937 random;
    std::filesystem::path root;
    std::string resources;
    RoomHost host{"room-key", "test"};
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
        host.Open(*items.value, Base(own), {std::move(history), {}, {}, 1 + random() % 60'000});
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
        UseSeat(own);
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
    static void UseSeat(Seat& seat) {
        const auto& place = seat.client->Room();
        seat.peer->source.UseSeat(static_cast<std::uint16_t>(place.member));
        seat.peer->map.UseCreationNumbers({static_cast<std::int32_t>(kMaximumRoomMembers), static_cast<std::int32_t>(place.seat % kMaximumRoomMembers)});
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
        const auto stage = seat.client->CurrentStage();
        seat.wire = std::make_unique<Wire>(room, secret);
        seat.connection = nextConnection++;
        host.Connected(seat.connection);
        seat.client->Moved();
        if (random() % 2) { // 那边先认出他来
            for (auto& message : seat.client->TakeOutgoing()) Require(host.Received(seat.connection, message, now), "hello on the new way");
            Require(!inside || host.Chat().size() == said, "nobody says that somebody left");
        }
        if (inside) host.Disconnected(old, now);
        Require(stage != RoomClient::Stage::Live || seat.client->CurrentStage() == stage, "moving is not seen");
        ++moves;
    }
    void OpenMap(Seat& seat, const std::string& sha) {
        const auto map = LoadMap(seat.file);
        auto parsed = WtgWctCodec{}.Parse(map.wtg, map.wct, library.catalog);
        Require(parsed.Succeeded(), "joiner reads the map");
        seat.peer = std::make_unique<Peer>(std::move(*parsed.value), library.catalog, random());
        seat.peer->units = ParseUnits(map.units);
        auto* peer = seat.peer.get();
        UseSeat(seat);
        seat.client->MapReady(peer->workspace, sha, [peer](const std::string& identities) -> Result<std::map<ItemKey, ItemValue>> {
            const auto table = TriggerIdentityTable::Decode(identities);
            if (!table) return Result<std::map<ItemKey, ItemValue>>::Failure("Collab", "TABLE", "table");
            if (const auto applied = ApplyIdentityTable(peer->document, *table); !applied.Succeeded()) return {std::nullopt, applied.diagnostics};
            peer->source.UseOrders(*table);
            return peer->workspace.Capture();
        });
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
        Require(seat.client->Received(message), seat.name + " accepts message " + std::to_string(static_cast<int>(*type)));
        const auto news = seat.client->TakeNews();
        if (news.stage && seat.client->CurrentStage() == RoomClient::Stage::Opening) {
            if (!seat.download) {
                seat.peer.reset();
                const auto old = seat.file;
                seat.file = root / (seat.name + "-" + std::to_string(random()) + ".map");
                seat.download = std::make_unique<MapDownload>(seat.file, old.empty() ? seats.front().file.parent_path() / "host0.map" : old);
            }
            Require(seat.wire->guest.Send(MapDownload::Request()), "want file");
        }
        if (type == RoomMessage::Welcome) {
            ++(seat.client->Room().resumed ? resumed : compared);
            if (seat.peer) UseSeat(seat); // 房间重开过时成员号换了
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
            if (own && !calm && random() % 300 == 0) { // 房主存盘；有时指纹要过一会儿才算好
                seat.file = Save(seat);
                auto signature = SignFile(seat.file);
                Require(signature.Succeeded(), "sign");
                host.SetBase(Base(seat), std::make_shared<const FileSignature>(std::move(*signature.value)));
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
            if (seat == seats.begin()) { Require(seat->client->Received(*out.message), "own reply"); continue; }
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

void TestRoomRules(const Library& library) {
    { // 名称最长的镜头也传得过去
        SubmitMessage sent;
        sent.change.writes.push_back({MakeMapItemKey(ItemKind::Camera, {0, std::string(512, 'v'), 3}), 0, nullptr});
        const auto received = UnpackMessage<SubmitMessage>(PackMessage(sent));
        Require(received && received->change.writes.front().key == sent.change.writes.front().key, "long names travel");
    }
    RoomRun run(library, 900, 1);
    auto& host = run.host;
    const auto send = [&](RoomHost::Connection connection, const auto& message) { return host.Received(connection, PackMessage(message), 1); };
    const auto first = [&](RoomHost::Connection connection) -> std::optional<RoomMessage> {
        std::optional<RoomMessage> type;
        for (const auto& out : host.TakeOutgoing()) if (out.to == connection && !type) type = MessageType(*out.message);
        return type;
    };
    HelloMessage hello;
    hello.version = "test"; hello.profile.name = "Guest";
    // 没进来的人什么也做不了。
    host.Connected(50);
    Require(!send(50, WantSnapshotMessage{}) && !send(50, WantFileMessage{}) && !send(50, SubmitMessage{}), "outsiders get nothing");
    // 协议不同。
    auto old = hello;
    old.protocol = kRoomProtocol + 1;
    host.Connected(51);
    Require(send(51, old) && first(51) == RoomMessage::Refused && host.TakeDropped() == std::vector<RoomHost::Connection>{51}, "another protocol is refused");
    // 房主拒绝。
    host.Connected(52);
    Require(send(52, hello) && first(52) == RoomMessage::Waiting && host.TakeRequests().size() == 1, "the host is asked");
    Require(!send(52, WantSnapshotMessage{}), "waiting is not inside");
    host.Decide(52, false, 1);
    Require(first(52) == RoomMessage::Refused, "declined");
    // 不合规则的内容：断开，不影响房间。
    host.Connected(53);
    Require(send(53, hello), "hello");
    host.Decide(53, true, 1);
    (void)host.TakeOutgoing();
    Require(!send(53, SubmitMessage{}), "submitting before comparing is refused");
    Require(send(53, WantSnapshotMessage{}), "snapshot");
    SharedChange change;
    change.clientNumber = 1;
    change.writes.push_back({MakeItemKey(ItemKind::Trigger, 123456), 0, MakeItemValue("broken")});
    const auto sequence = host.Ledger().Sequence();
    Require(!send(53, SubmitMessage{change}) && host.Ledger().Sequence() == sequence, "unreadable content never enters the room");
    Require(!send(53, SayMessage{false, std::string(100, 'x'), "hi", {}}) && !send(53, SayMessage{false, "all", "", {}}), "chat is checked");
    Require(!host.Received(53, "", 1) && !host.Received(53, std::string("\x7f\x01", 2), 1), "junk is refused");
    change.label = std::string(100'000, 'x');
    change.writes.clear();
    Require(!send(53, SubmitMessage{change}), "an endless label is refused");
    Require(!send(53, SetPresenceMessage{false, {{std::string(5000, 'x'), {}, {}, {}}, 1, false, {}}}), "presence is checked");
    Require(!send(53, SayMessage{false, "all", {}, {{{}, std::string(100'000, 'x'), {}}}}), "cards are checked");
    // 地图副本读不出来：告诉想下载的人，房间照常；换了新文件就能下载。
    const auto good = run.Base(run.seats.front());
    (void)host.TakeOutgoing();
    host.SetBase(good, nullptr);
    Require(send(53, WantFileMessage{}) && !first(53), "the signature is not ready yet");
    host.FileUnreadable();
    Require(first(53) == RoomMessage::NoFile && send(53, WantFileMessage{}) && first(53) == RoomMessage::NoFile, "nothing to download");
    auto signature = SignFile(good.file);
    Require(signature.Succeeded() && signature.value->blocks.size() > 3, "sign");
    const auto shared = std::make_shared<const FileSignature>(std::move(*signature.value));
    auto lost = good;
    lost.file += ".gone";
    host.SetBase(lost, shared);
    Require(send(53, WantFileMessage{}) && first(53) == RoomMessage::FileInfo && send(53, WantBlocksMessage{shared->sha256, {{0, 1}}}), "ask for blocks");
    Require(!host.NextFileData(53) && first(53) == RoomMessage::NoFile && host.Members().back().online, "a lost copy is reported and nobody is thrown out");
    host.SetBase(good, shared);
    Require(send(53, WantFileMessage{}) && first(53) == RoomMessage::FileInfo, "a new file works again");
    Require(!send(53, WantBlocksMessage{shared->sha256, {{1, 1}, {0, 1}}}) && !send(53, WantBlocksMessage{shared->sha256, {{0, 2}, {1, 1}}}), "blocks are asked in order, once");
    Require(send(53, WantBlocksMessage{shared->sha256, {{0, 2}}}) && send(53, WantBlocksMessage{shared->sha256, {{1, 1}}}), "a later request replaces the earlier one");
    Require(host.NextFileData(53) && !host.NextFileData(53), "one block is left");
    (void)host.TakeOutgoing();
    const auto member = host.Members().back().id;
    { // 任务：同一件只有先到的人领得到，别人不能替他了结；他不在线了才能接过来。
        using Action = EditTaskMessage::Action;
        using State = RoomTask::State;
        auto other = hello;
        other.profile.name = "Other";
        other.profile.assistant = true;
        host.Connected(54);
        Require(send(54, other), "hello");
        host.Decide(54, true, 1);
        const auto task = [&] { return host.Tasks().front(); };
        const auto edit = [&](RoomHost::Connection connection, Action action, std::uint64_t id, std::string text = {}) {
            return send(connection, EditTaskMessage{action, connection == 54, id, std::move(text), {}});
        };
        Require(edit(53, Action::Add, 0, "Paint the river") && task().state == State::Open && task().author == "Guest", "add a task");
        const auto id = task().id;
        Require(edit(54, Action::Take, id) && task().state == State::Taken && task().ownerName == "Other" && task().agent, "take it");
        (void)host.TakeOutgoing();
        Require(edit(53, Action::Take, id) && task().ownerName == "Other" && first(53) == RoomMessage::Tasks, "the second one is told who has it");
        Require(edit(53, Action::Finish, id) && edit(53, Action::Release, id) && task().state == State::Taken, "not theirs to finish or to give back");
        Require(edit(54, Action::Release, id) && task().state == State::Open && !task().owner, "give it back");
        // 请人做：请不到的人不算请；答应之前别人也能先领；不接的留个名字。
        const auto second = host.Members().back().id;
        const auto ask = [&](RoomHost::Connection connection, std::uint32_t to, bool agent) { return send(connection, EditTaskMessage{Action::Ask, false, id, {}, {}, 0, to, agent}); };
        Require(ask(53, second, true) && task().asked == second && task().askedAgent && task().asker == member && task().askedName == "Other" && task().askerName == "Guest"
            && task().state == State::Open, "ask somebody's assistant");
        Require(edit(53, Action::Decline, id) && task().asked == second, "only the one asked declines");
        Require(edit(54, Action::Decline, id) && !task().asked && task().declined == "Other", "declined");
        Require(ask(54, member, true) && !task().asked && ask(54, member, false) && task().asked == member && task().declined.empty(), "no assistant there, but a person");
        Require(ask(54, 0, false) && !task().asked && ask(54, 9999, false) && !task().asked, "nobody is asked any more");
        host.SetRights(second, 0);
        Require(ask(53, second, false) && !task().asked, "a viewer is not asked");
        host.SetRights(second, kEveryArea);
        Require(ask(53, second, true) && edit(54, Action::Take, id) && task().state == State::Taken && task().agent && ask(53, member, false) && task().asked == second,
            "take what was asked");
        host.Disconnected(54, 1);
        Require(edit(53, Action::Take, id) && task().ownerName == "Guest" && !task().agent, "take over from somebody who left");
        Require(edit(53, Action::Finish, id, "River done") && task().state == State::Done && task().result == "River done", "finish");
        Require(edit(53, Action::Take, id) && task().state == State::Done && edit(53, Action::Take, id + 9), "finished and unknown tasks stay as they are");
        Require(!edit(53, static_cast<Action>(9), id) && !edit(53, Action::Add, 0, std::string(100'000, 'x')), "tasks are checked");
        for (std::size_t i = 0; i < RoomTask::kMaximumCount; ++i) Require(edit(53, Action::Add, 0, "more"), "add");
        Require(host.Tasks().size() == RoomTask::kMaximumCount && task().id != id && edit(53, Action::Add, 0, "more") && host.Tasks().size() == RoomTask::kMaximumCount,
            "a full list drops finished tasks only");
        Require(edit(53, Action::Take, task().id) && edit(53, Action::Remove, host.Tasks().back().id) && host.Tasks().size() == RoomTask::kMaximumCount - 1, "remove");
        RoomHost again("room", "test");
        again.Open({}, {}, {{}, host.Tasks(), host.Channels()});
        Require(again.Tasks().size() == host.Tasks().size() && again.Tasks().front().state == State::Open && again.Tasks().front().ownerName.empty()
            && !again.Tasks().front().asked, "a reopened room keeps its tasks; nobody holds them");
        host.SetRights(member, 0);
        const auto last = host.Tasks().back().id;
        Require(edit(53, Action::Remove, last) && edit(53, Action::Take, last) && host.Tasks().back().id == last && host.Tasks().back().state == State::Open, "a viewer does not touch the list");
        Require(edit(53, Action::Add, 0, "An idea") && host.Tasks().back().text == "An idea", "but may suggest something");
        host.SetRights(member, kEveryArea);
        (void)host.TakeOutgoing(); (void)host.TakeDropped();
    }
    { // 频道：重名的不加，删掉以后说的话进“全部”，重开房间接着编号。
        using Action = EditChannelMessage::Action;
        const auto edit = [&](Action action, std::string id, std::string name) { return send(53, EditChannelMessage{action, std::move(id), std::move(name)}); };
        const auto names = [&] { std::string text; for (const auto& channel : host.Channels()) text += channel.id + "=" + channel.name + " "; return text; };
        Require(edit(Action::Add, {}, "Music") && edit(Action::Add, {}, "Boss") && names() == "c1=Music c2=Boss ", "add channels");
        (void)host.TakeOutgoing();
        Require(edit(Action::Add, {}, "Boss") && edit(Action::Rename, "c1", "Boss") && edit(Action::Rename, "c9", "x") && names() == "c1=Music c2=Boss " && !first(53), "no two with one name");
        Require(edit(Action::Rename, "c1", "Sound") && first(53) == RoomMessage::Channels && names() == "c1=Sound c2=Boss ", "rename");
        Require(send(53, SayMessage{false, "c2", "hi", {}}) && host.Chat().back().channel == "c2", "talk there");
        Require(edit(Action::Remove, "c2", {}) && names() == "c1=Sound " && send(53, SayMessage{false, "c2", "still here", {}}) && host.Chat().back().channel == "all", "words outlive a channel");
        Require(!edit(Action::Add, {}, {}) && !edit(Action::Add, {}, std::string(100, 'x')) && !edit(static_cast<Action>(7), "c1", "x"), "channels are checked");
        RoomHost again("room", "test");
        again.Open({}, {}, {{}, {}, {{"c7", "Sound"}}});
        host.SetRights(member, 0);
        Require(edit(Action::Add, {}, "Mine") && host.Channels().size() == 1, "a viewer adds none");
        host.SetRights(member, kEveryArea);
        for (std::size_t i = 0; i < 30; ++i) Require(edit(Action::Add, {}, "n" + std::to_string(i)), "add");
        Require(host.Channels().size() == RoomChannel::kMaximumCount && host.Channels()[1].id == "c3", "there is an end");
        (void)host.TakeOutgoing();
    }
    { // 等答复的人太多时后来的直接回绝，不会把房主的面板占满
        (void)host.TakeRequests();
        for (RoomHost::Connection connection = 60; connection < 68; ++connection) {
            host.Connected(connection);
            Require(send(connection, hello) && first(connection) == RoomMessage::Waiting, "eight may wait");
        }
        host.Connected(68);
        Require(send(68, hello) && first(68) == RoomMessage::Refused && host.TakeRequests().size() == 8, "the ninth is turned away");
        for (RoomHost::Connection connection = 60; connection < 68; ++connection) host.Decide(connection, false, 1);
        host.Connected(69);
        Require(send(69, hello) && first(69) == RoomMessage::Waiting, "there is room again");
        host.Disconnected(69, 1);
        // 每种消息有自己的长度上限
        Require(!host.Received(53, std::string(1, static_cast<char>(RoomMessage::SetPresence)) + std::string(20'000, '\0'), 1)
            && !host.Received(53, std::string(1, static_cast<char>(RoomMessage::Ping)) + std::string(20'000, '\0'), 1), "small messages stay small");
        (void)host.TakeOutgoing(); (void)host.TakeDropped();
    }
    { // 聊天记录很长时分几条补给新来的人，一条都不少
        std::vector<ChatEntry> history;
        for (std::uint64_t number = 1; number <= 300; ++number) history.push_back({number, 0, false, "Guest", "all", std::string(16'000, 'x') + std::to_string(number), {}, 1, {}});
        RoomHost again("room", "test");
        again.Open({}, {}, {history});
        again.Connected(1, true);
        RoomClient client({"Guest", {}}, "test");
        client.Connected();
        for (const auto& message : client.TakeOutgoing()) Require(again.Received(1, message, 1), "hello");
        std::size_t parts = 0;
        for (const auto& out : again.TakeOutgoing()) { parts += MessageType(*out.message) == RoomMessage::Chat; Require(out.message->size() < 2'000'000 && client.Received(*out.message), "each part is small"); }
        Require(parts > 3 && client.Chat().size() == history.size() && client.Chat().back().text == history.back().text, "the whole history arrives");
    }
    // 请出房间后旧凭证无效。
    host.Remove(member, 2);
    Require(host.TakeDropped().back() == 53 && std::ranges::none_of(host.Members(), [&](const auto& item) { return item.id == member && item.online; }), "removed");
}

// 来来回回的人再多，同时在房间里的人各有各的位子；走了的先给他留着，都有主了才收回离开最久的那个。
void TestSeats() {
    RoomHost host("room", "test");
    host.Open({}, {}, {{}, {}, {}, 60'000});
    std::map<RoomHost::Connection, WelcomeMessage> inside;
    RoomHost::Connection next = 1;
    std::int64_t now = 1;
    const auto join = [&](std::string token = {}) -> std::optional<WelcomeMessage> {
        const auto connection = next++;
        HelloMessage hello;
        hello.version = "test"; hello.profile.name = "Guest"; hello.token = std::move(token);
        host.Connected(connection, connection == 1);
        Require(host.Received(connection, PackMessage(hello), ++now), "hello");
        for (const auto& request : host.TakeRequests()) host.Decide(request.connection, true, now);
        std::optional<WelcomeMessage> welcome;
        for (const auto& out : host.TakeOutgoing()) {
            if (out.to != connection) continue;
            if (MessageType(*out.message) == RoomMessage::Welcome) welcome = UnpackMessage<WelcomeMessage>(*out.message);
            if (const auto refused = UnpackMessage<RefusedMessage>(*out.message)) Require(refused->reason == RefuseReason::Full, "the only reason is a full room");
        }
        (void)host.TakeDropped();
        if (welcome) inside.emplace(connection, *welcome);
        std::set<std::uint32_t> seats, colors;
        for (const auto& [other, place] : inside) Require(place.seat >= 1 && place.seat <= kMaximumRoomMembers && seats.insert(place.seat).second, "everybody inside has a seat of their own");
        for (const auto& member : host.Members()) if (member.online) Require(member.color < kMaximumRoomMembers && colors.insert(member.color).second, "and a colour");
        return welcome;
    };
    const auto leave = [&](std::uint32_t member) {
        const auto found = std::ranges::find_if(inside, [&](const auto& item) { return item.second.member == member; });
        host.Disconnected(found->first, ++now);
        auto place = std::move(found->second);
        inside.erase(found);
        return place;
    };
    for (std::uint32_t i = 0; i < kMaximumRoomMembers; ++i) {
        const auto welcome = join();
        Require(welcome && welcome->member == 60'000 + i && welcome->seat == i + 1, "seats are given in order");
    }
    Require(!join(), "the room is full");
    const auto first = leave(60'009), second = leave(60'004), third = leave(60'020);
    const auto back = join(second.token);
    Require(back && back->member == second.member && back->seat == second.seat, "somebody who comes back finds the old seat");
    const auto fresh = join(), last = join();
    Require(fresh && fresh->seat == first.seat && fresh->member == 60'032 && last && last->seat == third.seat, "the seat that was empty longest is given away first");
    Require(!join(first.token) && !join(), "no seat is left, not even for a former member");
    const auto gone = leave(60'001);
    const auto again = join(first.token);
    Require(again && again->member == first.member && again->seat == gone.seat, "a former member keeps the number and gets another seat");
    std::mt19937 random(5);
    std::vector<std::string> tokens;
    for (int round = 0; round < 400; ++round) {
        if (inside.size() > 1 && random() % 2) {
            auto at = std::next(inside.begin(), static_cast<std::ptrdiff_t>(random() % inside.size()));
            tokens.push_back(leave(at->second.member).token);
        } else if (!tokens.empty() && random() % 2) {
            const auto at = random() % tokens.size();
            if (join(tokens[at])) tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(at));
        } else (void)join();
    }
    RoomHost late("room", "test");
    late.Open({}, {}, {{}, {}, {}, 65'534});
    std::size_t welcomed = 0;
    for (RoomHost::Connection connection = 1; connection <= 5; ++connection) {
        HelloMessage hello;
        hello.version = "test"; hello.profile.name = "Guest";
        late.Connected(connection, true);
        Require(late.Received(connection, PackMessage(hello), 1), "hello");
        for (const auto& out : late.TakeOutgoing()) welcomed += out.to == connection && MessageType(*out.message) == RoomMessage::Welcome;
    }
    Require(welcomed == 2, "member numbers never go past what an id can hold");
}

// 房主那边出了问题、或者根本不是编辑器在说话：来宾不照单全收，本机的地图不动。
void TestUnreliableHost(const Library& library) {
    RoomRun run(library, 951, 2);
    run.Run(10);
    auto& seat = run.seats[1];
    const auto before = Fingerprint(seat.peer->document, seat.peer->workspace.State().Items());
    const auto sequence = seat.peer->workspace.State().Sequence();
    ChangeMessage change;
    change.change.sequence = sequence + 1; change.change.member = 9; change.change.clientNumber = 1;
    change.change.writes.push_back({MakeItemKey(ItemKind::Trigger, 123456), 0, MakeItemValue("broken")});
    Require(!seat.client->Received(PackMessage(change)), "unreadable content is refused");
    change.change.writes = {{{ItemKind::Trigger, "short"}, 0, nullptr}};
    Require(!seat.client->Received(PackMessage(change)), "so is a key that names nothing");
    Require(seat.peer->workspace.State().Sequence() == sequence && !seat.peer->workspace.HasIncoming()
        && Fingerprint(seat.peer->document, seat.peer->workspace.State().Items()) == before, "nothing was taken over");

    const auto greeted = [&](std::uint32_t member, std::uint32_t place) {
        RoomClient client({"Guest", {}}, "test");
        client.Connected();
        return client.Received(PackMessage(WelcomeMessage{member, "token", "room", {"map.w3x", "00", 1}, false, 1, 1, place}));
    };
    Require(greeted(7, 2) && !greeted(0, 2) && !greeted(70'000, 2) && !greeted(7, 0) && !greeted(7, kMaximumRoomMembers + 1), "the place in the room is checked");

    const auto comparing = [&](auto&& tell) {
        RoomClient client({"Guest", {}}, "test");
        client.Connected();
        Require(client.Received(PackMessage(WelcomeMessage{7, "token", "room", {"map.w3x", "00", 1}, false, 1, 1, 2})), "welcome");
        Peer peer(StartDocument(library.catalog), library.catalog, 3);
        client.MapReady(peer.workspace, "00", [&](const std::string&) { return peer.workspace.Capture(); });
        Require(client.CurrentStage() == RoomClient::Stage::Comparing, "comparing");
        tell(client);
    };
    const auto identities = [&] { const auto document = StartDocument(library.catalog); TriggerBinding binding; (void)binding.Reset(document); return binding.IdentityTable(document).Encode(); }();
    comparing([&](RoomClient& client) {
        Require(!client.Received(PackMessage(SnapshotMessage{1, identities, {{{ItemKind::Trigger, "short"}, 1, false, {}}}, true})), "a deleted row that names nothing is refused");
    });
    comparing([&](RoomClient& client) {
        const auto key = MakeItemKey(ItemKind::Trigger, 123456);
        Require(client.Received(PackMessage(SnapshotMessage{1, identities, {{key, 1, true, {}}}, true})), "a row to ask for");
        Require(!client.Received(PackMessage(ItemsMessage{{{key, 1, MakeItemValue("broken")}}})), "its content is checked when it arrives");
    });
}

// 光标位置不和别的消息排一队：比名单先到的等名单，人走了才到的不显示。换一条路连过来的人没有离开过。
void TestWays() {
    using Kind = MessageWay::Kind;
    RoomClient client({"Guest", {}}, "test");
    client.Connected();
    const auto look = [&](const char* id, bool agent = false) { return client.Received(PackMessage(PresenceMessage{3, agent, {{"triggers", "trigger", {}, id}, 1, false, {}}})); };
    const auto shown = [&] { const auto found = client.Presences().find({3, false}); return found == client.Presences().end() ? std::string{} : found->second.at.id; };
    const auto list = [&](bool online) {
        RoomMember own, other;
        own.id = 7; own.profile.name = "Guest";
        other.id = 3; other.profile.name = "Other"; other.online = online;
        return client.Received(PackMessage(MembersMessage{{other, own}}));
    };
    Require(look("early") && shown().empty(), "a position without a person is not shown");
    Require(client.Received(PackMessage(WelcomeMessage{7, "token", "room", {"map.w3x", "00", 1}, false, 1, 1, 2})) && shown().empty(), "welcome");
    Require(list(true) && shown() == "early" && client.TakeNews().presence, "it is shown when the list arrives");
    Require(look("now") && look("agent", true) && shown() == "now" && client.Presences().size() == 2, "and follows from then on");
    Require(list(false) && client.Presences().empty() && look("late") && client.Presences().empty(), "a late position does not bring back a person who left");

    RoomHost host("room", "test");
    host.Open({}, {{"map.w3x", "00", 1}, "nowhere", {}});
    HelloMessage hello;
    hello.version = "test"; hello.profile.name = "Host";
    const auto send = [&](RoomHost::Connection connection, const auto& message) { Require(host.Received(connection, PackMessage(message), 1), "accepted"); };
    host.Connected(1, true);
    send(1, hello);
    hello.profile.name = "Guest";
    host.Connected(2);
    send(2, hello);
    host.Decide(2, true, 1);
    for (const auto& out : host.TakeOutgoing()) if (out.to == 2 && MessageType(*out.message) == RoomMessage::Welcome) hello.token = UnpackMessage<WelcomeMessage>(*out.message)->token;
    const auto said = host.Chat().size();
    host.Connected(3);
    send(3, hello);
    Require(host.TakeDropped() == std::vector<RoomHost::Connection>{2} && host.Chat().size() == said && host.Members().size() == 2, "a second way in replaces the first without a word");
    host.Disconnected(2, 1);
    Require(host.Chat().size() == said && host.Members().back().online, "the end of the first way changes nothing");
    (void)host.TakeOutgoing();
    send(3, SetPresenceMessage{true, {}});
    send(3, SayMessage{false, "all", "hi", {}});
    const auto sent = host.TakeOutgoing();
    Require(sent.size() == 3 && sent[0].to == 1 && sent[0].way.kind == Kind::Latest && sent[0].way.slot == 5 && sent[1].way.kind == Kind::Talk, "positions have a slot for each place in the room");
    host.Disconnected(3, 1);
    host.Connected(4);
    send(4, hello);
    Require(host.Chat().size() == said + 3, "leaving and coming back is said");
}

// 有一台记的版本号和房间对不上（不该发生，发生了要能自己恢复，不能一直发不出去）。
void TestDivergedVersions(const Library& library) {
    for (unsigned seed = 931; seed < 934; ++seed) {
        RoomRun run(library, seed, 3);
        run.Run(20);
        auto& state = run.seats[1].peer->workspace.State();
        std::vector<std::tuple<ItemKey, ItemValue, std::uint64_t>> wrong;
        for (const auto& [key, entry] : state.Items()) if (entry.server) wrong.emplace_back(key, entry.server, entry.version + 7);
        for (auto& [key, server, version] : wrong) state.CatchUp(key, std::move(server), version);
        state.CatchUp({ItemKind::Object, std::string(1, char(ObjectData::ObjectType::Unit)) + "zzzz"}, nullptr, 9);
        run.Run(50);
        Require(run.healed > 0, "the wrong versions were noticed");
    }
}

// 只能看的人照样动手、断线、重连：房间里一处也不进，他自己那份也换回来。让他改以后又和别人一样。
void TestViewOnly(const Library& library) {
    for (unsigned seed = 941; seed < 946; ++seed) {
        RoomRun run(library, seed, 4);
        run.Run(10);
        const auto watcher = run.seats[2].client->Room().member;
        const auto from = [&](std::uint64_t sequence) {
            const auto changes = run.host.Ledger().Since(sequence);
            Require(changes.has_value(), "the journal goes back far enough");
            return std::ranges::count_if(*changes, [&](const auto& change) { return change->member == watcher; });
        };
        auto sequence = run.host.Ledger().Sequence();
        run.host.SetRights(watcher, 0);
        run.Run(60);
        Require(!run.seats[2].client->Rights() && run.host.Ledger().Sequence() > sequence && !from(sequence), "a viewer changes nothing");
        sequence = run.host.Ledger().Sequence();
        run.host.SetRights(watcher, kEveryArea);
        run.Run(100);
        Require(run.seats[2].client->Rights() == kEveryArea && from(sequence) > 0, "allowed to edit again");
        // 只让改一块：那一块里的照收，别的块里的退回去。
        for (const RoomRights area : {kTriggerArea, kObjectArea, kWorldArea}) {
            sequence = run.host.Ledger().Sequence();
            run.host.SetRights(watcher, area);
            run.Run(static_cast<std::size_t>(100 + 60 * (area == kTriggerArea ? 1 : area == kObjectArea ? 2 : 3)));
            const auto changes = run.host.Ledger().Since(sequence);
            std::size_t own = 0;
            for (const auto& change : *changes) {
                if (change->member != watcher) continue;
                ++own;
                for (const auto& write : change->writes) Require((AreasOf(write.key.kind) & area) != 0, "only the allowed area is changed");
            }
            Require(own > 0, "the allowed area is still open");
        }
    }
}

void TestReopenedRoom(const Library& library) {
    for (unsigned seed = 911; seed < 915; ++seed) {
        RoomRun run(library, seed, 3);
        run.Run(30);
        for (auto& seat : run.seats) for (int i = 0; i < 6; ++i) seat.peer->EditOrUndo(library.catalog); // 断线期间两边都接着改
        run.Reopen();
        run.Run(60);
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        const Library library;
        const auto begin = std::chrono::steady_clock::now();
        const auto lap = [&](const char* name) {
            std::cout << name << " ok at " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count() << " ms" << std::endl;
        };
        if (argc > 3) { // <人数> <每人修改次数> <随机种子…>
            for (int i = 3; i < argc; ++i) RoomRun(library, static_cast<unsigned>(std::stoul(argv[i])), std::stoul(argv[1])).Run(std::stoul(argv[2]));
            lap("long room");
            return 0;
        }
        TestChannel(); lap("channel");
        TestInvite(); lap("invite");
        TestFileBlocks(library); lap("file blocks");
        TestRoomRules(library); lap("room rules");
        TestWays(); lap("ways");
        TestSeats(); lap("seats");
        TestUnreliableHost(library); lap("unreliable host");
        for (unsigned seed = 1; seed <= 8; ++seed) RoomRun(library, seed, 2 + seed % 4).Run(80);
        lap("rooms");
        TestDivergedVersions(library); lap("wrong versions");
        TestReopenedRoom(library); lap("reopened rooms");
        TestViewOnly(library); lap("view only");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
