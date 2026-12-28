#include "RoomTestSupport.h"

namespace {
using namespace CollabTest;
ObjectData::ObjectKey Unit(std::string code) { return {ObjectData::ObjectType::Unit, std::move(code)}; }

// 网络随时断成几块，每一块里由名单上最前面的人接着开房间；接通以后人少的并到人多的那边，也有人的编辑器干脆没了。
// 分开期间谁加的东西、说的话、领的任务都不能丢，最后大家的地图一样。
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
    };
    const Library& library;
    std::mt19937 random;
    std::vector<Seat> seats;
    bool gentle = false; // 只加东西、不删，用来查有没有丢
    std::map<std::string, std::size_t> marks, words, tasks, removed; // 谁加的、谁说的、谁删的
    std::int64_t now = 0;
    std::size_t told = 0, added = 0, conflicts = 0, takeovers = 0, yields = 0, splits = 0, replaced = 0, crashes = 0;

    SplitRun(const Library& source, unsigned seed, std::size_t members, bool onlyAdding) : library(source), random(seed), gentle(onlyAdding) {
        RoomRun start(source, seed + 5000, members);
        start.Run(4);
        auto room = std::make_shared<Room>();
        room->host = std::move(start.host);
        for (std::size_t i = 0; i < members; ++i) {
            auto& from = start.seats[i];
            auto& seat = seats.emplace_back();
            seat.name = from.name;
            seat.peer = std::move(from.peer);
            seat.client = std::move(from.client);
            seat.member = seat.client->Room().member;
            if (i) { room->host.Disconnected(from.connection, 0); seat.client->Disconnected(); }
            else { seat.own = room; seat.link = Link{room, from.connection}; room->links[from.connection] = 0; }
            (void)seat.client->TakeNews();
        }
        for (std::size_t i = 0; i < members; ++i) {
            seats[i].client->SetPlaces({static_cast<std::uint16_t>(47800 + i), {"seat " + std::to_string(i)}});
            if (i) Connect(i, room);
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
        Require(room.host.TakeRequests().empty(), "everybody is recognised");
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
        Require(seat.client->Received(*message), seat.name + " accepts message " + std::to_string(static_cast<int>((*message)[0])));
        Require(seat.client->CurrentStage() != RoomClient::Stage::Opening && seat.client->CurrentStage() != RoomClient::Stage::Ended, seat.name + " stays inside");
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
        // 只有他自己见过的，跟着没了。
        std::erase_if(marks, [&](const auto& mark) { return mark.second == index && std::ranges::none_of(seats, [&](const auto& other) { return !other.gone && other.peer->units->FindObject(Unit(mark.first)); }); });
        std::erase_if(words, [&](const auto& word) { return word.second == index; });
        std::erase_if(tasks, [&](const auto& task) { const auto gone = removed.find(task.first); return task.second == index || (gone != removed.end() && gone->second == index); });
        std::erase_if(removed, [&](const auto& task) { return task.second == index; });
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
        seat.own->host.TakeOver(seat.client->Inherit(), {{"map.w3x", "00", 1}, "nowhere", {}}, 1 + random() % 60'000);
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
            Require(answer->host.member == other.member, "the host says who he is");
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
        static constexpr char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
        seat.peer->objects.Touch(ObjectData::ObjectType::Unit);
        if (Pick(4)) {
            const auto number = ++added; // 编号只用一次：编辑器没了的人加的，可能还在路上，晚些才到别人那里
            const std::string code{'m', digits[number / 1296 % 36], digits[number / 36 % 36], digits[number % 36]};
            Require(seat.peer->units->AddObject(code, "hfoo").Succeeded(), "add a unit");
            marks[code] = index;
        } else (void)seat.peer->units->SetModification(Unit("u001"), {"uhpm", std::nullopt, std::nullopt, std::nullopt}, ObjectData::Value(std::int32_t(Pick(900)))); // 大家抢着改的一处
        (void)seat.peer->workspace.RecordLocal();
    }
    void Talk(std::size_t index) {
        auto& client = *seats[index].client;
        const auto text = seats[index].name + " adds " + std::to_string(++told);
        if (Pick(3)) { words[text] = index; client.Say({false, "all", text, {}}); return; }
        if (const auto& list = client.Tasks(); !list.empty() && Pick(4) == 0) {
            const auto& task = list[static_cast<std::size_t>(Pick(static_cast<int>(list.size())))];
            removed[task.text] = index;
            EditTaskMessage message;
            message.action = EditTaskMessage::Action::Remove;
            message.id = task.id;
            client.EditTask(std::move(message));
            return;
        }
        tasks[text] = index;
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
        if (!seat.link) { if (Pick(20) == 0) Seek(index); return; }
        if (seat.own && Pick(40) == 0) { MeetOthers(index); if (!seat.link) return; }
        for (auto& message : seat.client->TakeOutgoing()) seat.link->up.push_back(std::make_shared<const std::string>(std::move(message)));
        const bool live = seat.client->CurrentStage() == RoomClient::Stage::Live;
        switch (Pick(9)) {
        case 0: if (!calm && Pick(3) == 0) Edit(index); break;
        case 1: if (live) { (void)seat.client->TakeBack(); (void)seat.client->Flush("edit", now); } break;
        case 2:
            if (live && seat.peer->workspace.HasIncoming()) {
                const auto outcome = seat.peer->workspace.Integrate();
                RequireWritten(*seat.peer, outcome);
                conflicts += outcome.notices.size();
            }
            break;
        case 3: if (!calm && Pick(12) == 0) Talk(index); break;
        case 4: case 5: for (auto left = Pick(6); left && seat.link && !seat.link->up.empty(); --left) ToHost(index); break;
        default: for (auto left = Pick(12); left && seat.link && !seat.link->down.empty(); --left) ToSeat(index); break;
        }
    }
    [[nodiscard]] bool Settled() const {
        const Room* room = nullptr;
        for (const auto& seat : seats) {
            if (seat.gone) continue;
            if (!seat.link || (room && room != seat.link->room.get())) return false;
            room = seat.link->room.get();
            const auto& state = seat.peer->workspace.State();
            if (seat.client->CurrentStage() != RoomClient::Stage::Live || !seat.link->up.empty() || !seat.link->down.empty() || state.HasUnsent() || state.HasIncoming()) return false;
        }
        return true;
    }
    [[nodiscard]] std::string State() const {
        std::string text;
        for (const auto& seat : seats) {
            const auto& state = seat.peer->workspace.State();
            text += "\n  " + seat.name + (seat.gone ? " gone" : "") + (seat.own ? " hosts" : "") + " part " + std::to_string(seat.part) + " stage " + std::to_string(static_cast<int>(seat.client->CurrentStage()))
                + " at " + std::to_string(state.Sequence()) + (state.HasUnsent() ? " unsent" : "") + (state.Waiting() ? " waiting" : "") + (state.HasIncoming() ? " incoming" : "")
                + (seat.link ? " with " + seats[seat.link->room->owner].name + " " + std::to_string(seat.link->up.size()) + "/" + std::to_string(seat.link->down.size()) : " alone") + " heirs";
            for (const auto member : seat.client->Succession().heirs) text += " " + std::to_string(SeatOf(member));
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
        Settle();
        Check();
    }
    void Settle() {
        std::size_t quiet = 0;
        for (std::size_t step = 0; quiet < 50; ++step) {
            Require(step < 400'000, "one room is left and it settles:" + State());
            Step(true);
            quiet = Settled() ? quiet + 1 : 0;
        }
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
            Require(seat.client->Chat().size() == host.Chat().size() && seat.client->Tasks() == host.Tasks(), "chat and tasks agree");
            for (const auto& [code, author] : marks) Require(seat.peer->units->FindObject(Unit(code)) != nullptr, code + " by " + seats[author].name + " is still there, seen by " + seat.name);
        }
        for (const auto& [text, author] : words) {
            const auto times = std::ranges::count(host.Chat(), text, &ChatEntry::text);
            Require(times == 1, "said once, heard once: " + text + ", " + std::to_string(times) + Story(host, first.client->Greeting().lineage, text));
        }
        for (const auto& [text, author] : tasks) {
            const auto times = std::ranges::count(host.Tasks(), text, &RoomTask::text);
            Require(times == (removed.contains(text) ? 0 : 1), "one task: " + text + ", " + std::to_string(times) + (removed.contains(text) ? " after it was removed" : ""));
        }
        for (const auto& [text, who] : removed) Require(std::ranges::find(host.Tasks(), text, &RoomTask::text) == host.Tasks().end(), "removed for good: " + text);
        std::cout << "split: members " << seats.size() << " splits " << splits << " takeovers " << takeovers << " yields " << yields << " crashes " << crashes << " reconnects " << replaced
                  << " changes " << host.Ledger().Sequence() - 1 << " units " << marks.size() << " words " << words.size() << " tasks " << tasks.size() << " removed " << removed.size() << std::endl;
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
    Require(!state.Rewind(9) && !state.Rewind(4), "neither forward nor before the beginning");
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
    Require(!state.Rewind(29) && state.Rewind(30) == 30, "no way back past a new beginning");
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
    std::size_t all = 1;
    for (std::size_t received = 0; received <= all; ++received) {
        try { all = SplitRun(library, 60, 4, true).ComesBackHalfway(received); }
        catch (const std::exception& error) { Require(false, "back halfway, " + std::to_string(received) + " received: " + error.what()); }
    }
    Require(all > 5, "the host tells him all at once");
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
                SplitRun(library, seed, 2 + seed % 4, seed % 2 == 0).Run(20'000, seed % 5 ? 0 : 1);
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
        for (unsigned seed = 1; seed <= 10; ++seed) std::cout << "seed " << seed << std::endl, SplitRun(library, seed, 3 + seed % 3, true).Run(20'000);
        lap("nothing is lost");
        for (unsigned seed = 21; seed <= 26; ++seed) SplitRun(library, seed, 3 + seed % 3, true).Run(20'000, 1 + seed % 2);
        lap("editors that are gone");
        for (unsigned seed = 41; seed <= 50; ++seed) SplitRun(library, seed, 3 + seed % 3, false).Run(12'000, seed % 3 ? 0 : 1);
        lap("everything at once");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
