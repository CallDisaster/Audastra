#include "RoomTestSupport.h"

namespace {
using namespace CollabTest;
ObjectData::ObjectKey Unit(std::string code) { return {ObjectData::ObjectType::Unit, std::move(code)}; }

// 网络随时断成几块，每一块里由名单上最前面的人接着开房间；接通以后人少的并到人多的那边，也有人的编辑器干脆没了。
// 分开期间谁加的东西、说的话、领的任务都不能丢，最后大家的地图一样。
// 还可以让新的人中途进来（那时房间可能正断成几块），或者让房主时不时换掉别人的权限。
struct SplitRun {
    struct Room {
        RoomHost host{"room-key", "test"};
        std::size_t owner = 0;
        bool open = true;
        RoomHost::Connection next = 1000;
        std::map<RoomHost::Connection, std::size_t> links;
        std::vector<RoomHost::Connection> late; // 其实已经断了，房主还没发现
    };
    struct Link {
        std::shared_ptr<Room> room;
        RoomHost::Connection id = 0;
        std::deque<std::shared_ptr<const std::string>> up, down; // 路上的；空指针是房主那边断开了
    };
    struct Seat {
        std::string name;
        std::unique_ptr<Peer> peer;
        std::unique_ptr<RoomClient> client;
        std::uint32_t member = 0;
        std::shared_ptr<Room> own, last;
        std::optional<Link> link;
        int part = 0;
        bool gone = false;
        RoomHost::Base base;      // 他手里的地图文件：接手以后，后来的人从这份开始
        std::int64_t joinAt = -1; // 中途来的人；-1 是一开始就在的
        bool entered = true;
    };
    const Library& library;
    std::mt19937 random;
    std::vector<Seat> seats;
    bool gentle = false; // 只加东西、不删，用来查有没有丢
    bool changingRights = false;
    std::map<std::string, std::size_t> marks, words, tasks, channels, removed; // 谁加的、谁说的、谁删的
    std::map<std::int32_t, std::size_t> placed; // 摆在地图上的
    std::map<std::string, RoomHost::Base> files; // 按指纹
    std::filesystem::path root;
    std::int64_t now = 0;
    std::size_t told = 0, added = 0, conflicts = 0, takeovers = 0, yields = 0, splits = 0, replaced = 0, crashes = 0, saved = 0, strangers = 0, limits = 0;

    SplitRun(const Library& source, unsigned seed, std::size_t members, bool onlyAdding) : library(source), random(seed), gentle(onlyAdding) {
        RoomRun start(source, seed + 5000, members);
        start.Run(4);
        root = start.root;
        const auto base = start.base;
        files[base.map.sha256] = base;
        auto room = std::make_shared<Room>();
        room->host = std::move(start.host);
        for (std::size_t i = 0; i < members; ++i) {
            auto& from = start.seats[i];
            auto& seat = seats.emplace_back();
            seat.name = from.name;
            seat.peer = std::move(from.peer);
            seat.client = std::move(from.client);
            seat.member = seat.client->Room().member;
            seat.base = base;
            if (i) { room->host.Disconnected(from.connection, 0); seat.client->Disconnected(); }
            else { seat.own = room; seat.link = Link{room, from.connection}; room->links[from.connection] = 0; }
            (void)seat.client->TakeNews();
        }
        for (std::size_t i = 0; i < members; ++i) {
            seats[i].client->SetPlaces({static_cast<std::uint16_t>(47800 + i), {"seat " + std::to_string(i)}});
            if (i) Connect(i, room);
        }
    }
    void AddNewcomers(std::size_t count, std::size_t within) {
        for (; count; --count) {
            auto& seat = seats.emplace_back();
            seat.name = "newcomer " + std::to_string(seats.size() - 1);
            seat.client = std::make_unique<RoomClient>(MemberProfile{seat.name, "picture"}, "test");
            seat.entered = false;
            seat.joinAt = static_cast<std::int64_t>(random() % within);
        }
    }
    [[nodiscard]] int Pick(int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); }
    [[nodiscard]] bool Reach(const Seat& seat, const std::shared_ptr<Room>& room) const { return room && room->open && !seats[room->owner].gone && seats[room->owner].part == seat.part; }
    [[nodiscard]] std::size_t SeatOf(std::uint32_t member) const {
        return static_cast<std::size_t>(std::ranges::find(seats, member, &Seat::member) - seats.begin());
    }

    // ---- 连接 ----
    void Connect(std::size_t index, std::shared_ptr<Room> room) {
        auto& seat = seats[index];
        const auto id = room->next++;
        room->links[id] = index;
        room->host.Connected(id, room->owner == index);
        if (seat.last != room) ++replaced;
        seat.last = room;
        seat.link = Link{std::move(room), id};
        seat.client->Connected();
    }
    // 把房主要发的分到各条路上；ask 是正在问谁让谁的那一条，返回给它的回答。
    std::optional<MeetAnswerMessage> Distribute(Room& room, RoomHost::Connection ask = 0) {
        std::optional<MeetAnswerMessage> answer;
        for (const auto& request : room.host.TakeRequests()) { // 中途来的人，断开以后接手的房主可能还没见过他
            const auto who = room.links.find(request.connection);
            Require(who != room.links.end() && seats[who->second].joinAt >= 0, "everybody is recognised");
            room.host.Decide(request.connection, true, now);
            ++strangers;
        }
        const auto road = [&](RoomHost::Connection id) -> Link* {
            const auto seat = room.links.find(id);
            if (seat == room.links.end()) return nullptr;
            auto& link = seats[seat->second].link;
            return link && link->id == id && link->room.get() == &room ? &*link : nullptr;
        };
        for (auto& out : room.host.TakeOutgoing()) {
            if (ask && out.to == ask) answer = UnpackMessage<MeetAnswerMessage>(*out.message);
            else if (auto* link = road(out.to)) link->down.push_back(out.message);
        }
        for (const auto id : room.host.TakeDropped()) if (auto* link = road(id)) link->down.push_back(nullptr);
        return answer;
    }
    void ToHost(std::size_t index) {
        auto& link = *seats[index].link;
        const auto message = std::move(link.up.front());
        link.up.pop_front();
        if (!link.room->open) return;
        Require(link.room->host.Received(link.id, *message, now), seats[index].name + ": the host accepts " + Why(*message));
        Distribute(*link.room);
    }
    void ToSeat(std::size_t index) {
        auto& seat = seats[index];
        const auto message = std::move(seat.link->down.front());
        seat.link->down.pop_front();
        if (!message) { seat.link.reset(); seat.client->Disconnected(); return; }
        const bool live = seat.client->CurrentStage() == RoomClient::Stage::Live;
        Require(seat.client->Received(*message), seat.name + " accepts message " + std::to_string(static_cast<int>((*message)[0])));
        const auto stage = seat.client->CurrentStage();
        if (live && stage == RoomClient::Stage::Comparing && MessageType(*message) != RoomMessage::Welcome)
            Require(false, seat.name + " has strayed from the room" + Strays(seat.link->room->host.Ledger(), seat.peer->workspace.State()));
        Require((stage != RoomClient::Stage::Opening || !seat.entered) && stage != RoomClient::Stage::Ended, seat.name + " stays inside");
        if (MessageType(*message) == RoomMessage::Welcome) {
            Require(seat.joinAt >= 0 || seat.member == seat.client->Room().member, seat.name + " keeps his number");
            seat.member = seat.client->Room().member;
            if (seat.peer) UseSeat(*seat.peer, seat.client->Room());
        }
        if (seat.entered || stage != RoomClient::Stage::Live) return;
        seat.entered = true;
        seat.client->SetPlaces({static_cast<std::uint16_t>(47800 + index), {"seat " + std::to_string(index)}});
    }
    // 中途来的人把地图打开；房间不认得他打开的那份时会再说一遍要哪份。编辑器有时用已经打开的，有时重新打开。
    void Open(std::size_t index) {
        auto& seat = seats[index];
        const auto& sha = seat.client->Room().map.sha256;
        if (!seat.peer || seat.base.map.sha256 != sha || Pick(2)) {
            seat.peer.reset();
            seat.base = files.at(sha);
            seat.peer = OpenPeer(seat.base.file, library.catalog, random());
        }
        Join(*seat.peer, *seat.client, sha);
    }
    void Save(std::size_t index) { // 房主存盘：后来的人从新的一份开始
        auto& seat = seats[index];
        if (!seat.peer->MaySave(library.catalog)) return;
        const auto file = root / ("split" + std::to_string(saved++) + ".map");
        SaveMap(file, *seat.peer, library.catalog, "resources");
        seat.base = {{"map.w3x", RoomRun::Sha(file), std::filesystem::file_size(file)}, file, seat.peer->source.Binding().IdentityTable(seat.peer->document).Encode()};
        files[seat.base.map.sha256] = seat.base;
        seat.own->host.SetBase(seat.base, nullptr);
    }
    void ChangeRights(std::size_t host) {
        static constexpr RoomRights some[]{kEveryArea, kEveryArea, 0, kTriggerArea, kObjectArea | kWorldArea};
        const auto& other = seats[static_cast<std::size_t>(Pick(static_cast<int>(seats.size())))];
        if (other.member) seats[host].own->host.SetRights(other.member, some[Pick(5)]);
        Distribute(*seats[host].own);
        ++limits;
    }
    // 断了：路上的有几条还到得了，其余的没了。房主有时过一会儿才发现。
    void Cut(std::size_t index) {
        auto& seat = seats[index];
        for (auto left = random() % (seat.link->up.size() + 1); left; --left) ToHost(index);
        for (auto left = random() % (seat.link->down.size() + 1); left && seat.link; --left) ToSeat(index);
        if (!seat.link) return;
        auto room = seat.link->room;
        const auto id = seat.link->id;
        seat.link.reset();
        seat.client->Disconnected();
        if (Pick(2)) { room->host.Disconnected(id, now); Distribute(*room); } else room->late.push_back(id);
    }
    void Split(int parts) {
        ++splits;
        for (auto& seat : seats) seat.part = Pick(parts);
        for (std::size_t i = 0; i < seats.size(); ++i) if (seats[i].link && seats[seats[i].link->room->owner].part != seats[i].part) Cut(i);
    }
    // 编辑器没了，和它开的房间一起。
    void Crash(std::size_t index) {
        ++crashes;
        auto& seat = seats[index];
        if (seat.link && !seat.own) Cut(index);
        seat.gone = true;
        for (std::size_t i = 0; i < seats.size(); ++i) if (i != index && seats[i].link && seats[i].link->room == seat.own) Cut(i);
        if (seat.own) seat.own->open = false;
        seat.link.reset();
        // 只有他自己见过的，跟着没了。还没进来的人打开的是他存的那份，多出来的不算：进来时以房间里的为准。
        std::erase_if(marks, [&](const auto& mark) { return mark.second == index && std::ranges::none_of(seats, [&](const auto& other) { return !other.gone && other.entered && other.peer->units->FindObject(Unit(mark.first)); }); });
        std::erase_if(placed, [&](const auto& mark) { return mark.second == index && std::ranges::none_of(seats, [&](const auto& other) { return !other.gone && other.entered && HasPlaced(other, mark.first); }); });
        std::erase_if(words, [&](const auto& word) { return word.second == index; });
        for (auto* list : {&tasks, &channels}) std::erase_if(*list, [&](const auto& one) { const auto gone = removed.find(one.first); return one.second == index || (gone != removed.end() && gone->second == index); });
        std::erase_if(removed, [&](const auto& one) { return one.second == index; });
    }

    // ---- 换房主：和编辑器里的规则相同，只是不计时 ----
    void Seek(std::size_t index) {
        auto& seat = seats[index];
        const auto& list = seat.client->Succession();
        auto order = list.heirs;
        if (const auto next = seat.client->HandedTo()) order.insert(order.begin(), next);
        else if (Reach(seat, seat.last)) return Connect(index, seat.last);
        // 知道地址的都找一遍；名单太旧、或者刚进来就断了的，靠中转服务器找。
        for (const auto& row : list.rows) if (const auto other = SeatOf(row.member); other < seats.size() && Reach(seat, seats[other].own)) return Connect(index, seats[other].own);
        if (Pick(40) == 0) for (const auto& other : seats) if (Reach(seat, other.own)) return Connect(index, other.own);
        const bool early = Pick(8) == 0; // 没等前面的人：同时有两个人接着开
        for (const auto member : order) {
            const auto other = SeatOf(member);
            if (other == index) { if (seat.client->MayTakeOver()) TakeOver(index); return; }
            if (!early && other < seats.size() && !seats[other].gone && seats[other].part == seat.part) return; // 等他先开
        }
    }
    void TakeOver(std::size_t index) {
        ++takeovers;
        auto& seat = seats[index];
        seat.own = std::make_shared<Room>();
        seat.own->owner = index;
        seat.own->host.TakeOver(seat.client->Inherit(), seat.base, 1 + random() % 60'000);
        Keeper(seat, true);
        Connect(index, seat.own);
    }
    static void Keeper(Seat& seat, bool keeper) { seat.peer->workspace.SetKeeper(keeper); seat.peer->ground.SetKeeper(keeper); }
    void MeetOthers(std::size_t index) {
        auto& seat = seats[index];
        for (std::size_t i = 0; i < seats.size(); ++i) {
            auto& other = seats[i];
            if (i == index || other.gone || !other.own || !Reach(seat, other.own)) continue;
            const auto ask = other.own->next++;
            other.own->host.Connected(ask);
            Require(other.own->host.Received(ask, PackMessage(seat.client->Greeting()), now), "a greeting is accepted");
            const auto answer = Distribute(*other.own, ask);
            other.own->host.Disconnected(ask, now);
            Require(answer.has_value(), "and answered");
            if (!answer->come) continue;
            Require(answer->host.member == other.member, "the host says who he is: " + std::to_string(answer->host.member) + ", not " + std::to_string(other.member) + State());
            return HandOver(index, i);
        }
    }
    void HandOver(std::size_t index, std::size_t to) {
        ++yields;
        auto& seat = seats[index];
        auto room = std::exchange(seat.own, nullptr);
        room->host.HandOver({seats[to].member, {}}, false, now);
        seat.link.reset(); // 自己的那条不等
        Distribute(*room);
        room->open = false;
        seat.client->Disconnected();
        Keeper(seat, false);
        if (seats[to].own) Connect(index, seats[to].own);
    }

    // ---- 每一步 ----
    void Edit(std::size_t index) {
        auto& seat = seats[index];
        if (!gentle) return seat.peer->EditOrUndo(library.catalog);
        if (Pick(4)) return Pick(3) || seat.joinAt >= 0 ? AddUnit(index) : PlaceUnit(index); // 分成好几块时，各块新来的人编号仍可能撞上
        seat.peer->objects.Touch(ObjectData::ObjectType::Unit);
        (void)seat.peer->units->SetModification(Unit("u001"), {"uhpm", std::nullopt, std::nullopt, std::nullopt}, ObjectData::Value(std::int32_t(Pick(900)))); // 大家抢着改的一处
        (void)seat.peer->workspace.RecordLocal();
    }
    void AddUnit(std::size_t index) {
        static constexpr char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
        auto& peer = *seats[index].peer;
        peer.objects.Touch(ObjectData::ObjectType::Unit);
        const auto number = ++added; // 编号只用一次：编辑器没了的人加的，可能还在路上，晚些才到别人那里
        const std::string code{'m', digits[number / 1296 % 36], digits[number / 36 % 36], digits[number % 36]};
        Require(peer.units->AddObject(code, "hfoo").Succeeded(), "add a unit");
        marks[code] = index;
        (void)peer.workspace.RecordLocal();
    }
    void PlaceUnit(std::size_t index) { // 在地图上摆一个单位，金子数当记号
        auto& peer = *seats[index].peer;
        const auto map = peer.map.SharedSnapshot();
        auto file = *map->Units();
        auto unit = *std::ranges::find_if(file.units, [](const auto& row) { return row.rawcode != "sloc"; });
        unit.gold = static_cast<std::int32_t>(100'000 + ++added);
        unit.creationId = *map->Numbers().After(std::ranges::max(file.units, {}, &UnitPlacement::creationId).creationId);
        placed[unit.gold] = index;
        file.units.push_back(std::move(unit));
        const auto done = peer.map.EditUnits(file);
        Require(done.Succeeded(), "place a unit: " + Reason(done.diagnostics));
        (void)peer.workspace.RecordLocal();
    }
    [[nodiscard]] static bool HasPlaced(const Seat& seat, std::int32_t gold) {
        const auto file = *seat.peer->map.SharedSnapshot()->Units();
        return std::ranges::count(file.units, gold, &UnitPlacement::gold) == 1;
    }
    void Talk(std::size_t index) {
        auto& client = *seats[index].client;
        const auto text = seats[index].name + " adds " + std::to_string(++told);
        // 权限换来换去时房主不一定收；中途来的人换到没见过他的房间，会把话再说一遍。这两种只看最后大家是不是一样。
        const bool sure = !changingRights && seats[index].joinAt < 0;
        const auto keep = [&](auto& list, const std::string& name) { if (sure) list[name] = index; };
        if (Pick(3)) { keep(words, text); client.Say({false, "all", text, {}}); return; }
        if (changingRights || seats.size() > 5) if (Pick(4) == 0) {
            const auto& list = client.Channels();
            if (list.size() < 10) { keep(channels, text); client.EditChannel({EditChannelMessage::Action::Add, {}, text}); return; }
            const auto& channel = list[static_cast<std::size_t>(Pick(static_cast<int>(list.size())))];
            if (!sure) return;
            removed[channel.name] = index;
            client.EditChannel({EditChannelMessage::Action::Remove, channel.id, {}});
            return;
        }
        if (const auto& list = client.Tasks(); !list.empty() && Pick(4) == 0) {
            const auto& task = list[static_cast<std::size_t>(Pick(static_cast<int>(list.size())))];
            if (!sure) return;
            removed[task.text] = index;
            EditTaskMessage message;
            message.action = EditTaskMessage::Action::Remove;
            message.id = task.id;
            client.EditTask(std::move(message));
            return;
        }
        keep(tasks, text);
        client.EditTask({EditTaskMessage::Action::Add, false, 0, text, {}});
    }
    void Step(bool calm) {
        ++now;
        const auto index = static_cast<std::size_t>(Pick(static_cast<int>(seats.size())));
        auto& seat = seats[index];
        if (seat.gone) return;
        if (!calm && Pick(700) == 0) Split(1 + Pick(3));
        if (seat.own && !seat.own->late.empty() && Pick(30) == 0) {
            seat.own->host.Disconnected(seat.own->late.back(), now);
            seat.own->late.pop_back();
            Distribute(*seat.own);
        }
        if (!seat.link) {
            if (Pick(20)) return;
            if (seat.entered) return Seek(index);
            if (now >= seat.joinAt) for (const auto& other : seats) if (Reach(seat, other.own)) return Connect(index, other.own); // 用邀请码找到的
            return;
        }
        if (seat.own && Pick(40) == 0) { MeetOthers(index); if (!seat.link) return; }
        if (seat.own && now % 8 == 0) { seat.own->host.Check(now, 0); Distribute(*seat.own); }
        if (seat.own && !calm && Pick(300) == 0 && seats.size() > 5) Save(index);
        if (seat.own && changingRights) {
            if (!calm) { if (Pick(60) == 0) ChangeRights(index); }
            else for (const auto& member : seat.own->host.Members()) if (member.rights != kEveryArea) { seat.own->host.SetRights(member.id, kEveryArea); Distribute(*seat.own); }
        }
        if (seat.client->CurrentStage() == RoomClient::Stage::Opening && Pick(10) == 0) Open(index);
        for (auto& message : seat.client->TakeOutgoing()) seat.link->up.push_back(std::make_shared<const std::string>(std::move(message)));
        const bool live = seat.client->CurrentStage() == RoomClient::Stage::Live;
        switch (Pick(9)) {
        case 0: if (!calm && seat.entered && Pick(3) == 0) Edit(index); break;
        case 1: if (live) { (void)seat.client->TakeBack(); (void)seat.client->Flush("edit", now); } break;
        case 2:
            if (live && seat.peer->workspace.HasIncoming()) {
                const auto outcome = seat.peer->workspace.Integrate();
                RequireWritten(*seat.peer, outcome);
                conflicts += outcome.notices.size();
            }
            break;
        case 3: if (!calm && seat.entered && Pick(12) == 0) Talk(index); break;
        case 4: case 5: for (auto left = Pick(6); left && seat.link && !seat.link->up.empty(); --left) ToHost(index); break;
        default: for (auto left = Pick(12); left && seat.link && !seat.link->down.empty(); --left) ToSeat(index); break;
        }
    }
    [[nodiscard]] bool Settled() const {
        const Room* room = nullptr;
        for (const auto& seat : seats) {
            if (seat.gone) continue;
            if (!seat.link || !seat.entered || (room && room != seat.link->room.get())) return false;
            room = seat.link->room.get();
            const auto& state = seat.peer->workspace.State();
            if (seat.client->CurrentStage() != RoomClient::Stage::Live || !seat.link->up.empty() || !seat.link->down.empty() || state.HasUnsent() || state.HasIncoming()) return false;
        }
        return true;
    }
    [[nodiscard]] std::string State() const {
        std::string text;
        for (const auto& seat : seats) {
            if (!seat.peer) { text += "\n  " + seat.name + " stage " + std::to_string(static_cast<int>(seat.client->CurrentStage())); continue; }
            const auto& state = seat.peer->workspace.State();
            text += "\n  " + seat.name + (seat.gone ? " gone" : "") + (seat.own ? " hosts" : "") + " part " + std::to_string(seat.part) + " stage " + std::to_string(static_cast<int>(seat.client->CurrentStage()))
                + " at " + std::to_string(state.Sequence()) + (state.HasUnsent() ? " unsent" : "") + (state.Waiting() ? " waiting" : "") + (state.HasIncoming() ? " incoming" : "")
                + (seat.link ? " with " + seats[seat.link->room->owner].name + " " + std::to_string(seat.link->up.size()) + "/" + std::to_string(seat.link->down.size()) : " alone") + " heirs";
            for (const auto member : seat.client->Succession().heirs) text += " " + std::to_string(SeatOf(member));
            for (const auto& key : state.Unsent()) {
                const auto& entry = state.Items().at(key);
                text += "\n    unsent " + std::to_string(static_cast<int>(key.kind)) + "/" + std::to_string(ItemStableId(key)) + (seat.peer->workspace.Allowed(key) ? "" : ", not allowed") + (seat.peer->workspace.Held(key) ? ", held" : "")
                    + (ReadableItem(key, entry.doc) ? "" : ", unreadable") + "\n      base " + (entry.base ? Visible(*entry.base) : "none") + "\n      doc  " + (entry.doc ? Visible(*entry.doc) : "none");
            }
        }
        return text;
    }
    void Run(std::size_t steps, std::size_t crash = 0) {
        for (std::size_t step = 0; step < steps; ++step) {
            Step(false);
            if (crash && step == steps / 2) for (; crash; --crash) { // 先没的是房主
                auto index = static_cast<std::size_t>(std::ranges::find_if(seats, [](const auto& seat) { return seat.own && !seat.gone; }) - seats.begin());
                if (index < seats.size()) Crash(index);
            }
        }
        for (auto& seat : seats) seat.part = 0;
        if (Settle()) Check();
    }
    // 房主把大家的权限都收了，接着他的编辑器没了：剩下的人都没资格接手，这个房间就到此为止。
    [[nodiscard]] bool Over() const {
        return changingRights && std::ranges::none_of(seats, [](const auto& seat) { return !seat.gone && ((seat.own && seat.own->open) || seat.client->MayTakeOver()); });
    }
    bool Settle() {
        std::size_t quiet = 0;
        for (std::size_t step = 0; quiet < 50; ++step) {
            if (Over()) return false;
            Require(step < 400'000, "one room is left and it settles:" + State());
            Step(true);
            quiet = Settled() ? quiet + 1 : 0;
        }
        return true;
    }
    void HostIsGone() { // 房主的编辑器没了，由第二个人接着开；第三个人先到，第四个人晚一点
        Gone(0);
        TakeOver(1);
        Connect(2, seats[1].own);
        for (int i = 0; i < 40; ++i) { Send(2); Receive(2); }
    }
    void HandOverTo(std::size_t next) { // 房主说好由谁接着开，自己走
        auto room = seats[0].own;
        TakeOver(next);
        room->host.HandOver({seats[next].member, {}}, true, now);
        Distribute(*room);
        room->open = false;
        seats[0].gone = true;
    }
    // 第二个人断线时，第三个人加了任务和频道、说了话，第四个人又删掉了其中两样；他接回来，刚收到前面几条，房主的编辑器就没了，由他接着开。
    // 返回房主一共要给他几条。
    std::size_t ComesBackHalfway(std::size_t received) {
        Settle();
        const auto room = seats[0].own;
        room->host.Disconnected(seats[1].link->id, now);
        Distribute(*room);
        Drop(1);
        tasks["a task"] = words["a line"] = 2;
        seats[2].client->EditTask({EditTaskMessage::Action::Add, false, 0, "a task", {}});
        seats[2].client->EditChannel({EditChannelMessage::Action::Add, {}, "a channel"});
        seats[2].client->Say({false, "all", "a line", {}});
        seats[2].client->EditTask({EditTaskMessage::Action::Add, false, 0, "a short task", {}});
        seats[2].client->EditChannel({EditChannelMessage::Action::Add, {}, "a short channel"});
        Send(2);
        Receive(3);
        EditTaskMessage remove;
        remove.action = EditTaskMessage::Action::Remove;
        remove.id = std::ranges::find(seats[3].client->Tasks(), "a short task", &RoomTask::text)->id;
        seats[3].client->EditTask(remove);
        seats[3].client->EditChannel({EditChannelMessage::Action::Remove, std::ranges::find(seats[3].client->Channels(), "a short channel", &RoomChannel::name)->id, {}});
        seats[3].client->Say({false, "all", "not needed", {}});
        tasks["a short task"] = 2;
        words["not needed"] = removed["a short task"] = 3;
        Send(3);
        Connect(1, room);
        Send(1);
        const auto all = seats[1].link->down.size();
        for (auto left = (std::min)(received, all); left; --left) ToSeat(1);
        Gone(0);
        Require(seats[1].client->MayTakeOver(), "he may take over");
        TakeOver(1);
        Connect(2, seats[1].own); Connect(3, seats[1].own);
        Settle();
        Check();
        const auto channels = [&](const char* name) { return std::ranges::count(seats[1].own->host.Channels(), name, &RoomChannel::name); };
        Require(channels("a channel") == 1 && channels("a short channel") == 0, "one channel");
        return all;
    }
    // 第二个人断线时，第三个人把大家都有的任务和频道删了，自己也走了；第二个人接回来，刚收到前面几条，房主的编辑器就没了，由他接着开。
    // 他听说了哪些已经删掉，就不能再把手里的旧清单摆出来：没有人会再说一遍。outdated 记下“听说了、清单还是旧的”遇到过没有。
    std::size_t HearsWhatIsGone(std::size_t received, bool& outdated) {
        Settle();
        seats[2].client->EditTask({EditTaskMessage::Action::Add, false, 0, "an old task", {}});
        seats[2].client->EditChannel({EditChannelMessage::Action::Add, {}, "an old channel"});
        Settle();
        const auto room = seats[0].own;
        const auto& late = *seats[1].client;
        const auto task = std::ranges::find(late.Tasks(), "an old task", &RoomTask::text)->id;
        const auto channel = std::ranges::find(late.Channels(), "an old channel", &RoomChannel::name)->id;
        const auto leaves = [&](std::size_t index) {
            room->host.Disconnected(seats[index].link->id, now);
            Distribute(*room);
            Drop(index);
        };
        leaves(1);
        EditTaskMessage remove;
        remove.action = EditTaskMessage::Action::Remove;
        remove.id = task;
        seats[2].client->EditTask(remove);
        seats[2].client->EditChannel({EditChannelMessage::Action::Remove, channel, {}});
        Send(2);
        leaves(2);
        seats[2].gone = true;
        Connect(1, room);
        Send(1);
        const auto all = seats[1].link->down.size();
        for (auto left = (std::min)(received, all); left; --left) ToSeat(1);
        const auto gone = late.Inherit().gone;
        const bool heard = std::ranges::find(gone, task) != gone.end();
        outdated = outdated || (heard && std::ranges::find(late.Tasks(), task, &RoomTask::id) != late.Tasks().end());
        Gone(0);
        TakeOver(1);
        Connect(3, seats[1].own);
        Settle();
        Check();
        const auto& host = seats[1].own->host;
        const bool back = std::ranges::find(host.Tasks(), task, &RoomTask::id) != host.Tasks().end() || std::ranges::find(host.Channels(), channel, &RoomChannel::id) != host.Channels().end();
        Require(!heard || !back, "what he knows is gone stays gone");
        return all;
    }
    // ---- 一步一步安排好的 ----
    void SetLife(std::size_t index, int value) { // 大家都有的那个单位的生命值
        auto& peer = *seats[index].peer;
        peer.objects.Touch(ObjectData::ObjectType::Unit);
        Require(peer.units->SetModification(Unit("u001"), {"uhpm", std::nullopt, std::nullopt, std::nullopt}, ObjectData::Value(std::int32_t(value))).Succeeded(), "edit");
        (void)peer.workspace.RecordLocal();
    }
    [[nodiscard]] bool HasLife(std::size_t index, int value) const {
        const auto& rows = seats[index].peer->units->FindObject(Unit("u001"))->modifications;
        const auto row = std::ranges::find_if(rows, [](const auto& one) { return one.key.fieldId == "uhpm"; });
        return row != rows.end() && row->value == ObjectData::Value(std::int32_t(value));
    }
    void Pack(std::size_t index) { for (auto& message : seats[index].client->TakeOutgoing()) seats[index].link->up.push_back(std::make_shared<const std::string>(std::move(message))); }
    void Send(std::size_t index) { Pack(index); while (!seats[index].link->up.empty()) ToHost(index); }
    void Receive(std::size_t index) { while (seats[index].link && !seats[index].link->down.empty()) ToSeat(index); }
    void Drop(std::size_t index) { seats[index].link.reset(); seats[index].client->Disconnected(); }
    void Gone(std::size_t host) { // 房主的编辑器没了，连着他的都断开
        const auto room = seats[host].own;
        room->open = false;
        seats[host].gone = true;
        for (std::size_t i = 0; i < seats.size(); ++i) if (i != host && seats[i].link && seats[i].link->room == room) Drop(i);
    }
    // 第二个人逐条对照：清单是房间走到第 n 次时的，要补的那条拿到手时已经是第 n+1 次的了。接着房主又没了，由只走到第 n 次的人接着开。
    void FetchedLaterThanListed() {
        Settle();
        Drop(1);
        const auto edits = [&](int value) { SetLife(2, value); Require(seats[2].client->Flush("life", now), "the third one edits"); Send(2); Receive(2); };
        edits(50); // 接手的人只有从接手那一刻起的逐条记录：差得更早的只能对照
        Receive(3);
        Gone(0);
        TakeOver(2);
        Connect(3, seats[2].own);
        for (int i = 0; i < 6; ++i) for (const std::size_t who : {2, 3}) { Send(who); Receive(who); }
        edits(100);
        Receive(3);
        Connect(1, seats[2].own);
        Send(1); Receive(1);
        Send(1); Receive(1);
        Pack(1);
        Require(seats[1].client->CurrentStage() == RoomClient::Stage::Comparing && !seats[1].link->up.empty(), "he asks for what he does not have");
        edits(200);
        Send(1); Receive(1);
        Require(seats[1].client->CurrentStage() == RoomClient::Stage::Live && seats[1].peer->workspace.State().Sequence() == seats[3].peer->workspace.State().Sequence() + 1, "the other one does not know the last change");
        Gone(2);
        TakeOver(3);
        Connect(1, seats[3].own);
        Settle();
        Check();
    }
    void SendsUnit(std::size_t index) {
        AddUnit(index);
        Require(seats[index].client->Flush("a unit", now), "it is sent");
        Send(index); Receive(index);
    }
    std::size_t Newcomer(std::size_t host = 0) { // 新来的人
        AddNewcomers(1, 1);
        const auto index = seats.size() - 1;
        auto& seat = seats[index];
        Connect(index, seats[host].own);
        for (int i = 0; i < 8; ++i) {
            if (seat.client->CurrentStage() == RoomClient::Stage::Opening) Open(index);
            Send(index); Receive(index);
        }
        Require(seat.entered, "he is in");
        (void)seat.peer->workspace.Integrate();
        return index;
    }
    // 刚进来的人加了东西，房主收下了，别人还没听说有这个人，房主就没了：接手的人不认得他，他加的也不能丢。
    // behind：接手的人连他进来以前的那次修改都没收到，他手里最早的内容比两边分开时还晚。
    void StrangerKeepsHisWork(bool behind) {
        Settle();
        if (behind) SendsUnit(2);
        const auto index = Newcomer();
        auto& seat = seats[index];
        AddUnit(index);
        SetLife(index, 333);
        Require(seat.client->Flush("a unit", now), "it is sent");
        Send(index); Receive(index);
        Require(!seat.peer->workspace.State().HasUnsent(), "and accepted");
        const auto known = strangers;
        Gone(0);
        TakeOver(1);
        Connect(2, seats[1].own); Connect(index, seats[1].own);
        Settle();
        Check();
        Require(strangers == known + 1, "the new host has never heard of him");
        for (std::size_t i = 1; i < seats.size(); ++i) Require(HasLife(i, 333), "what he changed stays, seen by " + seats[i].name);
    }
    // 房主没了以前进来一个人，接手的人还没听说；接手以后又进来一个。两个人各摆了一个单位，都要留着。
    void SomebodyNewOnBothSides() {
        Settle();
        const auto places = [&](std::size_t who) {
            PlaceUnit(who);
            Require(seats[who].client->Flush("a unit", now), "it is sent");
            Send(who); Receive(who);
        };
        const auto first = Newcomer();
        places(first);
        Gone(0);
        TakeOver(1);
        Connect(2, seats[1].own);
        for (int i = 0; i < 4; ++i) for (const std::size_t who : {1, 2}) { Send(who); Receive(who); }
        const auto second = Newcomer(1);
        places(second);
        Connect(first, seats[1].own);
        Settle();
        Check();
        Require(placed.size() == 2, "two units");
    }
    // 房主刚收了他的权限，他听到了，接班的名单却还是旧的，房主就没了：由下一个人接着开，他的权限照旧。
    void JustRestricted() {
        Settle();
        auto& down = seats[1].link->down;
        seats[0].own->host.SetRights(seats[1].member, kTriggerArea);
        Distribute(*seats[0].own);
        for (bool heard = false; !heard; ToSeat(1)) heard = MessageType(*down.front()) == RoomMessage::Members;
        const auto& heirs = seats[1].client->Succession().heirs;
        Require(!down.empty() && std::ranges::find(heirs, seats[1].member) != heirs.end() && !seats[1].client->MayTakeOver(), "the list is old, his rights are not");
        Receive(2);
        Gone(0);
        Require(seats[2].client->MayTakeOver(), "the next one may");
        TakeOver(2);
        Connect(1, seats[2].own);
        Settle();
        Check();
        Require(seats[2].client->Rights() == kEveryArea && seats[1].client->Rights() == kTriggerArea, "as it was before");
    }
    // 他换到不认得他的房间，接班的名单里有他了、座位表还没到，那边的房主就没了：手里那份座位表是上一个房间的，里面没有他现在的编号。
    void ListedWithoutTheWill() {
        Settle();
        const auto index = Newcomer();
        Gone(0);
        TakeOver(1);
        Connect(index, seats[1].own);
        Send(index); Receive(index);
        Send(index); // 房主知道了他的地址，才把他排进去
        for (auto& down = seats[index].link->down; MessageType(*down.front()) != RoomMessage::Will;) {
            ToSeat(index);
            Require(!down.empty(), "there is a will");
        }
        Gone(1);
        Require(!seats[index].client->MayTakeOver(), "he waits for somebody who knows everybody");
        TakeOver(2);
        Connect(index, seats[2].own);
        Settle();
        Check();
    }
    // 他换到另一边，那边的聊天到了、内容还没对照完就断开，又回原来的房间：聊天要是原来这边的。
    void TurnsBackHalfway() {
        Settle();
        const auto room = seats[0].own;
        room->host.Disconnected(seats[1].link->id, now);
        Distribute(*room);
        Drop(1);
        SendsUnit(2);
        const auto index = Newcomer();
        const auto says = [&](std::size_t who, const char* text) {
            words[text] = who;
            seats[who].client->Say({false, "all", text, {}});
            Send(who);
        };
        TakeOver(1);
        Send(1); Receive(1);
        for (const auto* text : {"here 1", "here 2"}) says(2, text);
        for (const auto* text : {"there 1", "there 2", "there 3", "there 4", "there 5"}) says(1, text);
        Receive(index);
        room->host.Disconnected(seats[index].link->id, now);
        Drop(index);
        Connect(index, seats[1].own);
        Send(index); Receive(index);
        Require(seats[index].client->CurrentStage() == RoomClient::Stage::Comparing && std::ranges::count(seats[index].client->Chat(), "there 5", &ChatEntry::text), "he has not compared yet:" + State());
        seats[1].own->host.Disconnected(seats[index].link->id, now);
        Drop(index);
        Connect(index, room);
        for (int i = 0; i < 4; ++i) { Send(index); Receive(index); }
        Require(seats[index].client->CurrentStage() == RoomClient::Stage::Live && SameChat(*seats[index].client, room->host), "what was said here");
        Settle();
        Check();
    }
    [[nodiscard]] static bool SameChat(const RoomClient& client, const RoomHost& host) {
        return std::ranges::equal(client.Chat(), host.Chat(), [](const auto& mine, const auto& theirs) { return mine.number == theirs.number && mine.member == theirs.member && mine.text == theirs.text; });
    }
    // 这句话在房间里出现在哪里，前后各是谁说的第几句。
    static std::string Story(const RoomHost& host, const RoomLineage& lineage, const std::string& text) {
        std::string told = " eras";
        for (const auto& era : lineage) told += " " + std::to_string(era.id % 1000) + ":" + std::to_string(era.sequence) + "/" + std::to_string(era.chat);
        for (const auto& entry : host.Chat()) told += "\n  " + std::to_string(entry.number) + " at " + std::to_string(entry.timeMs) + " " + std::to_string(entry.member) + "#" + std::to_string(entry.word) + " " + entry.text + (entry.text == text ? " <--" : "");
        return told;
    }
    void Check() {
        const auto& first = *std::ranges::find_if(seats, [](const auto& seat) { return !seat.gone; });
        const auto& host = first.link->room->host;
        const auto expected = Fingerprint(first.peer->document, first.peer->workspace.State().Items());
        for (const auto& seat : seats) {
            if (seat.gone) continue;
            if (Fingerprint(seat.peer->document, seat.peer->workspace.State().Items()) != expected)
                Require(false, seat.name + " ends identical:" + Difference(first.peer->document, first.peer->workspace.State().Items(), seat.peer->document, seat.peer->workspace.State().Items()));
            for (const auto& [key, entry] : host.Ledger().Items()) {
                const auto& items = seat.peer->workspace.State().Items();
                const auto found = items.find(key);
                Require(found != items.end() && found->second.version == entry.version && SameValue(found->second.server, entry.value),
                    seat.name + " knows what is in the room: item " + std::to_string(static_cast<int>(key.kind)) + "/" + std::to_string(ItemStableId(key)) + " is at " + std::to_string(entry.version));
            }
            Require(SameChat(*seat.client, host) && seat.client->Tasks() == host.Tasks() && seat.client->Channels() == host.Channels(), "chat, tasks and channels agree");
            for (const auto& [code, author] : marks) Require(seat.peer->units->FindObject(Unit(code)) != nullptr, code + " by " + seats[author].name + " is still there, seen by " + seat.name);
            for (const auto& [gold, author] : placed) Require(HasPlaced(seat, gold), "the unit placed by " + seats[author].name + " is still there, seen by " + seat.name);
        }
        for (const auto& [text, author] : words) {
            const auto times = std::ranges::count(host.Chat(), text, &ChatEntry::text);
            Require(times == 1, "said once, heard once: " + text + ", " + std::to_string(times) + Story(host, first.client->Greeting().lineage, text));
        }
        for (const auto& [text, author] : tasks) {
            const auto times = std::ranges::count(host.Tasks(), text, &RoomTask::text);
            Require(times == (removed.contains(text) ? 0 : 1), "one task: " + text + ", " + std::to_string(times) + (removed.contains(text) ? " after it was removed" : ""));
        }
        for (const auto& [text, author] : channels) {
            const auto times = std::ranges::count(host.Channels(), text, &RoomChannel::name);
            Require(times == (removed.contains(text) ? 0 : 1), "one channel: " + text + ", " + std::to_string(times) + (removed.contains(text) ? " after it was removed" : ""));
        }
        for (const auto& [text, who] : removed)
            Require(std::ranges::find(host.Tasks(), text, &RoomTask::text) == host.Tasks().end() && std::ranges::find(host.Channels(), text, &RoomChannel::name) == host.Channels().end(), "removed for good: " + text);
        std::cout << "split: members " << seats.size() << " splits " << splits << " takeovers " << takeovers << " yields " << yields << " crashes " << crashes << " reconnects " << replaced
                  << " changes " << host.Ledger().Sequence() - 1 << " units " << marks.size() << " words " << words.size() << " tasks " << tasks.size() << " channels " << channels.size() << " removed " << removed.size()
                  << " strangers " << strangers << " saves " << saved << " limits " << limits << std::endl;
    }
};

void TestLineage() {
    const RoomLineage first{{1, 40, 7}}, second{{1, 30, 5}, {2, 55, 9}}, third{{1, 30, 5}, {2, 50, 8}, {3, 60, 12}};
    const auto at = [](const RoomLineage& left, const RoomLineage& right) {
        const auto one = WhereTheyPart(left, right), other = WhereTheyPart(right, left);
        Require(one.has_value() == other.has_value() && (!one || (one->sequence == other->sequence && one->chat == other->chat)), "both sides find the same place");
        return one ? std::to_string(one->sequence) + "/" + std::to_string(one->chat) : std::string("none");
    };
    Require(at(first, second) == "30/5" && at(first, third) == "30/5" && at(second, third) == "50/8" && at(first, {{9, 3, 3}}) == "none" && at({}, first) == "none", "where they part");
    Require(LineageAt(third, 70, 20) == RoomLineage{{1, 30, 5}, {2, 50, 8}, {3, 70, 20}} && LineageAt(third, 50, 11) == RoomLineage{{1, 30, 5}, {2, 50, 8}, {3, 50, 11}}
        && LineageAt(third, 45, 20) == RoomLineage{{1, 30, 5}, {2, 45, 8}} && LineageAt(third, 70, 6) == RoomLineage{{1, 30, 5}, {2, 50, 6}, {3, 70, 6}} && LineageAt(third, 0, 20) == RoomLineage{{1, 0, 5}} && LineageAt({}, 5, 5).empty(), "on the way there");
}

// 退回到第几次修改：那以后收下的变回本机的修改，还没并进文档的留在原处。
void TestRewind() {
    SharedState state;
    const auto key = [](std::uint64_t id) { return MakeItemKey(ItemKind::Trigger, id); };
    const auto value = [](const char* text) { return MakeItemValue(text); };
    state.Reset({{key(1), {value("a"), value("a"), value("a"), 1}}, {key(2), {value("b"), value("b"), value("b"), 1}}}, 5, 7);
    const auto entry = [&](std::uint64_t id) { return state.Items().at(key(id)); };
    const auto remote = [&](std::uint64_t sequence, std::uint64_t id, ItemValue content) {
        SharedChange change;
        change.sequence = sequence; change.member = 9; change.clientNumber = sequence;
        change.writes.push_back({key(id), entry(id).version, std::move(content)});
        Require(state.OnRemote(change), "remote");
    };
    const auto local = [&](std::uint64_t id, const char* text) { const std::vector<SharedState::LocalEdit> edits{{key(id), entry(id).doc, value(text)}}; state.RecordLocal(edits); };
    remote(6, 1, value("a6"));
    state.CommitIncoming(key(1), entry(1).server, entry(1).server);
    local(1, "mine 7");
    const auto sent = state.TakeOutgoing("", 0);
    Require(sent && state.OnAccepted(sent->clientNumber, 7), "own change");
    remote(8, 2, value("b8")); // 还没并进文档
    Require(!state.Rewind(9), "not forward");
    auto late = state; // 分开以后才进来的：退到进来的那时为止
    Require(late.Rewind(4) == 5 && late.Sequence() == 5 && *late.Items().at(key(1)).server == "a" && *late.Items().at(key(1)).base == "a" && *late.Items().at(key(1)).doc == "mine 7", "no further than the beginning");
    late.StartFrom(key(1), value("a4"));
    late.StartFrom(key(2), nullptr);
    Require(*late.Items().at(key(1)).base == "a4" && late.Unsent().contains(key(1)) && late.Unsent().contains(key(2)) && late.Unmerged().empty(), "what the others left alone is an own change");
    Require(state.Rewind(6) == 6 && state.Sequence() == 6, "go back");
    Require(*entry(1).server == "a6" && entry(1).version == 6 && *entry(1).base == "a6" && *entry(1).doc == "mine 7" && state.Unsent().contains(key(1)) && !state.Unmerged().contains(key(1)),
        "what was accepted after that is an own change again");
    Require(*entry(2).server == "b" && entry(2).version == 1 && *entry(2).doc == "b" && !state.Unsent().contains(key(2)) && !state.Unmerged().contains(key(2)), "what was never merged leaves no trace");
    const auto again = state.TakeOutgoing("", 0);
    Require(again && again->writes.size() == 1 && again->writes.front().baseVersion == 6 && *again->writes.front().value == "mine 7", "and is sent again");
    Require(state.Rewind(6) == 6 && state.WaitingNumber() == again->clientNumber, "nothing is undone: the answer may still come");
    Require(state.Rewind(5) == 5 && *entry(1).server == "a" && *entry(1).base == "a" && !state.Waiting() && state.Rewind(5) == 5, "further back, twice");
    // 整份对照补齐的那一段只能整段退。
    state.CatchUp(key(2), value("b19"), 19, 20);
    state.CatchUp(key(3), value("c12"), 12, 20);
    state.Rejoin(7, 20, true);
    remote(21, 2, value("b21"));
    Require(state.Rewind(20) == 20 && *entry(2).server == "b19" && state.Rewind(14) == 5 && state.Sequence() == 5 && *entry(2).server == "b" && !entry(3).server, "in one go");
    state.Rejoin(7, 30, false);
    Require(state.Rewind(29) == 30 && state.Rewind(30) == 30, "no way back past a new beginning");
}

// 换房主以前删掉的任务不会回来，后来由别人接过去的也还是他的。
void TestSettledTasksStaySettled(const Library& library) {
    using Action = EditTaskMessage::Action;
    for (const bool leaves : {false, true}) {
        SplitRun run(library, 61, 4, true);
        run.Settle();
        const auto host = [&]() -> const RoomHost& { return run.seats[1].link->room->host; };
        const auto task = [&](std::string_view text) { return std::ranges::find(host().Tasks(), text, &RoomTask::text); };
        const auto say = [&](std::size_t who, EditTaskMessage message) { run.seats[who].client->EditTask(std::move(message)); run.Settle(); };
        for (const auto* text : {"removed", "passed on", "done"}) say(2, {Action::Add, false, 0, text, {}});
        const auto id = [&](std::string_view text) { return task(text)->id; };
        const auto on = [&](Action action, std::uint64_t which) { EditTaskMessage message; message.action = action; message.id = which; return message; };
        say(3, on(Action::Remove, id("removed")));
        say(2, on(Action::Take, id("passed on")));
        say(2, on(Action::Release, id("passed on")));
        say(3, on(Action::Take, id("passed on")));
        say(3, on(Action::Finish, id("done")));
        run.seats[3].client->Say({false, "all", "I am on it", {}});
        run.Settle();
        const auto before = host().Tasks();
        Require(before.size() == 2 && task("passed on")->owner == run.seats[3].member && task("done")->state == RoomTask::State::Done, "as said");
        if (leaves) { run.HandOverTo(1); } else run.HostIsGone();
        run.Settle();
        Require(&host() == &run.seats[1].own->host, "the second one goes on");
        std::string now;
        for (const auto& one : host().Tasks()) now += " " + one.text + "/" + std::to_string(static_cast<int>(one.state)) + "/" + std::to_string(one.owner);
        Require(host().Tasks() == before, std::string(leaves ? "handed over" : "gone") + ": the list is the same:" + now);
    }
}

// 改了一处，房主收下了，可是回执还没到就断了线，接着又改了同一处：接回来以后是后改的那个，不算和别人冲突。
void TestUnansweredChange(const Library& library) {
    for (const bool hostStays : {true, false}) {
        SplitRun run(library, 62, 3, true);
        run.Settle();
        auto& seat = run.seats[2];
        const auto before = run.seats[0].own->host.Ledger().Sequence();
        run.SetLife(2, 111);
        Require(seat.client->Flush("first", 1), "it is sent");
        run.Send(2);
        run.Receive(1);
        Require(run.seats[0].own->host.Ledger().Sequence() == before + 1 && seat.peer->workspace.State().Waiting(), "the host has it, the answer is still on the way");
        const auto conflicts = run.conflicts;
        if (hostStays) {
            const auto id = seat.link->id;
            run.Drop(2);
            run.seats[0].own->host.Disconnected(id, run.now);
            (void)run.Distribute(*run.seats[0].own);
            run.SetLife(2, 222);
        } else {
            run.SetLife(2, 222);
            run.HostIsGone();
        }
        run.Settle();
        run.Check();
        for (std::size_t i = 0; i < run.seats.size(); ++i)
            Require(run.seats[i].gone || run.HasLife(i, 222), std::string(hostStays ? "same host" : "new host") + ": the later value stays, seen by " + run.seats[i].name);
        Require(run.conflicts == conflicts, "nobody has a conflict with himself");
    }
}

void TestComingBackHalfway(const Library& library) {
    const auto stoppedAnywhere = [&](const std::string& name, auto&& comeBack) {
        std::size_t all = 1;
        for (std::size_t received = 0; received <= all; ++received) {
            SplitRun run(library, 60, 4, true);
            try { all = comeBack(run, received); }
            catch (const std::exception& error) { Require(false, name + ", " + std::to_string(received) + " received: " + error.what()); }
        }
        Require(all > 5, "the host tells him all at once");
    };
    stoppedAnywhere("back halfway", [](SplitRun& run, std::size_t received) { return run.ComesBackHalfway(received); });
    bool outdated = false;
    stoppedAnywhere("hears what is gone", [&](SplitRun& run, std::size_t received) { return run.HearsWhatIsGone(received, outdated); });
    Require(outdated, "he hears what is gone before he gets the new list");
}

// 能接手的人都有一份凭证。其中有人被请出去，或者不让他接手了，留下的人要知道，接手的人也接着知道。
struct SmallRoom {
    struct Seat { RoomClient client; RoomHost::Connection connection; };
    RoomHost host{"room-key", "test"};
    std::vector<std::unique_ptr<Seat>> seats;

    void Pass() {
        for (bool busy = true; busy;) {
            busy = false;
            for (auto& seat : seats) for (auto& message : seat->client.TakeOutgoing()) { busy = true; Require(host.Received(seat->connection, message, 1), "leak: accepted"); }
            for (const auto& request : host.TakeRequests()) { busy = true; host.Decide(request.connection, true, 1); }
            for (const auto& out : host.TakeOutgoing()) for (auto& seat : seats) if (seat->connection == out.to) { busy = true; Require(seat->client.Received(*out.message), "leak: understood"); }
            (void)host.TakeDropped();
        }
    }
    void Enter(std::uint16_t count) { // 第一个是房主
        for (std::uint16_t i = 0; i < count; ++i) {
            auto& seat = *seats.emplace_back(new Seat{RoomClient({"Seat " + std::to_string(i), {}}, "test"), i + 1u});
            seat.client.SetPlaces({static_cast<std::uint16_t>(47800 + i), {"seat"}});
            host.Connected(seat.connection, i == 0);
            seat.client.Connected();
            Pass();
        }
    }
    [[nodiscard]] std::uint32_t Id(std::size_t index) const { return seats[index]->client.Room().member; }
    [[nodiscard]] bool Leaked(std::size_t index) const { return seats[index]->client.Leaked(); }
};
void TestLeak() {
    const RoomHost::Base base{{"map.w3x", "00", 1}, "nowhere", {}};
    for (const int way : {0, 1, 2}) {
        SmallRoom room;
        room.host.Open({}, base);
        room.Enter(4);
        Require(room.seats[1]->client.Succession().heirs.size() == 4 && !room.Leaked(0) && !room.Leaked(1), "leak: everybody is trusted at first");
        const auto id = room.Id(3);
        if (way == 0) room.host.SetRights(id, 0);
        if (way == 2) { room.host.Disconnected(room.seats[3]->connection, 2); room.Pass(); } // 已经断线的也一样
        if (way != 0) { room.seats.pop_back(); room.host.Remove(id, 3); }
        room.Pass();
        Require(room.Leaked(0) && room.Leaked(1) && room.Leaked(2), "leak: nobody hears of it, way " + std::to_string(way));
        const auto& heirs = room.seats[1]->client.Succession().heirs;
        Require(std::ranges::find(heirs, id) == heirs.end(), "leak: he may still take over, way " + std::to_string(way));
    }
    RoomInheritance from;
    from.lineage = {{1, 1, 0}};
    from.will.leaked = true;
    SmallRoom next;
    next.host.TakeOver(std::move(from), base, 1);
    next.Enter(2);
    Require(next.Leaked(0) && next.Leaked(1), "leak: forgotten when somebody took over");
}
} // namespace

// 人更多：有的中途才来，有的场次房主还时不时换掉别人的权限。
void Busy(const Library& library, unsigned seed) {
    SplitRun run(library, seed, 3 + seed % 2, seed % 3 == 0);
    run.AddNewcomers(3, 15'000);
    run.changingRights = seed % 3 == 1;
    run.Run(24'000, seed % 5 ? 0 : 1);
}

int main(int argc, char** argv) {
    try {
        const Library library;
        const auto begin = std::chrono::steady_clock::now();
        const auto lap = [&](const char* name) {
            std::cout << name << " ok at " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count() << " ms" << std::endl;
        };
        if (argc > 1) { // 随机种子…
            for (int i = 1; i < argc; ++i) {
                const auto seed = static_cast<unsigned>(std::stoul(argv[i]));
                std::cout << "seed " << seed << std::endl;
                if (seed < 1'000'000) SplitRun(library, seed, 2 + seed % 4, seed % 2 == 0).Run(20'000, seed % 5 ? 0 : 1);
                else Busy(library, seed);
            }
            return 0;
        }
        TestLineage(); lap("lineage");
        TestRewind(); lap("rewind");
        TestLeak(); lap("leak");
        TestComingBackHalfway(library); lap("back halfway");
        TestSettledTasksStaySettled(library); lap("settled tasks");
        TestUnansweredChange(library); lap("unanswered change");
        SplitRun(library, 63, 4, true).FetchedLaterThanListed(); lap("fetched later than listed");
        for (const bool behind : {false, true}) SplitRun(library, 64, 3, true).StrangerKeepsHisWork(behind);
        lap("a stranger's work");
        SplitRun(library, 65, 3, true).TurnsBackHalfway(); lap("turns back halfway");
        SplitRun(library, 66, 3, true).ListedWithoutTheWill(); lap("listed without the will");
        SplitRun(library, 67, 3, true).SomebodyNewOnBothSides(); lap("somebody new on both sides");
        SplitRun(library, 68, 3, true).JustRestricted(); lap("just restricted");
        for (unsigned seed = 1; seed <= 10; ++seed) std::cout << "seed " << seed << std::endl, SplitRun(library, seed, 3 + seed % 3, true).Run(20'000);
        lap("nothing is lost");
        for (unsigned seed = 21; seed <= 26; ++seed) SplitRun(library, seed, 3 + seed % 3, true).Run(20'000, 1 + seed % 2);
        lap("editors that are gone");
        for (unsigned seed = 41; seed <= 50; ++seed) SplitRun(library, seed, 3 + seed % 3, false).Run(12'000, seed % 3 ? 0 : 1);
        lap("everything at once");
        for (unsigned seed = 1'000'001; seed <= 1'000'012; ++seed) Busy(library, seed);
        lap("newcomers and rights");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
