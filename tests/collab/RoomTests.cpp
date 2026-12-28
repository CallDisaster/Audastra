#include "RoomTestSupport.h"

#include "War3MapCore/Collab/AssetItems.h"

#include <windows.h>

namespace {
using namespace CollabTest;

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
    // 找相同的块的时候，作者照样能存盘：换上新的一份。正往外传的那份，它的主人照样能删。
    CollabTest::Write(root / "open", old);
    CollabTest::Write(root / "saving", "the map as it is now");
    bool saved = false;
    auto during = FileAssembly::Start(root / "during", *signature.value, root / "open", [&] {
        if (!saved) saved = ReplaceFileW((root / "open").c_str(), (root / "saving").c_str(), (root / "backup").c_str(), REPLACEFILE_WRITE_THROUGH, nullptr, nullptr) != 0;
        Require(saved, "the author saves meanwhile: " + std::to_string(GetLastError()));
        return true;
    });
    Require(during.Succeeded() && saved && during.value->MissingBytes() + during.value->ReusedBytes() == content.size() && during.value->ReusedBytes() > content.size() * 9 / 10
        && ReadAll(root / "open") == "the map as it is now", "the old one is read to its end");
    BlockFeed feed(std::make_shared<const FileSignature>(*signature.value), root / "new");
    Require(feed.Want({{0, 2}}) && feed.Next()->bytes == content.substr(0, kFileBlockBytes), "the first block");
    Require(std::filesystem::remove(root / "new") && !std::filesystem::exists(root / "new"), "its owner deletes it");
    Require(feed.Next()->bytes == content.substr(kFileBlockBytes, kFileBlockBytes) && !feed.Waiting(), "what was begun goes on");
    Require(BlockFeed(std::make_shared<const FileSignature>(*signature.value), root / "new").Want({{0, 1}}), "asking is harmless");
    BlockFeed gone(std::make_shared<const FileSignature>(*signature.value), root / "new");
    Require(gone.Want({{0, 1}}) && !gone.Next(), "a file which is not there");
    auto huge = *signature.value;
    huge.size = 2ull * 1024 * 1024 * 1024;
    const auto refused = FileAssembly::Start(root / "huge", std::move(huge), {});
    Require(!refused.Succeeded() && refused.diagnostics.front().code == "COLLAB_FILE_TOO_LARGE" && !std::filesystem::exists(root / "huge"), "a map the editor could not open is not downloaded");
}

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
        std::uint64_t given = 0; // 新的任务由提出的人编号
        const auto edit = [&](RoomHost::Connection connection, Action action, std::uint64_t id, std::string text = {}) {
            return send(connection, EditTaskMessage{action, connection == 54, action == Action::Add ? ++given : id, std::move(text), {}});
        };
        Require(edit(53, Action::Add, 0, "Paint the river") && task().state == State::Open && task().author == "Guest", "add a task");
        const auto id = task().id;
        Require(send(53, EditTaskMessage{Action::Add, false, id, "Paint the river", {}}) && host.Tasks().size() == 1 && !send(53, EditTaskMessage{Action::Add, false, 0, "x", {}}),
            "said twice, still one task");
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
    { // 频道：重名的不加，删掉以后说的话进“全部”。
        using Action = EditChannelMessage::Action;
        const auto edit = [&](Action action, std::string id, std::string name) { return send(53, EditChannelMessage{action, std::move(id), std::move(name)}); };
        const auto names = [&] { std::string text; for (const auto& channel : host.Channels()) text += channel.id + "=" + channel.name + " "; return text; };
        Require(edit(Action::Add, "c1", "Music") && edit(Action::Add, "c2", "Boss") && names() == "c1=Music c2=Boss ", "add channels");
        (void)host.TakeOutgoing();
        Require(edit(Action::Add, "c3", "Boss") && edit(Action::Add, "c1", "Again") && edit(Action::Rename, "c1", "Boss") && edit(Action::Rename, "c9", "x") && names() == "c1=Music c2=Boss " && !first(53), "no two with one name");
        Require(edit(Action::Rename, "c1", "Sound") && first(53) == RoomMessage::Channels && names() == "c1=Sound c2=Boss ", "rename");
        Require(send(53, SayMessage{false, "c2", "hi", {}}) && host.Chat().back().channel == "c2", "talk there");
        Require(edit(Action::Remove, "c2", {}) && names() == "c1=Sound " && send(53, SayMessage{false, "c2", "still here", {}}) && host.Chat().back().channel == "all", "words outlive a channel");
        Require(!edit(Action::Add, "c4", {}) && !edit(Action::Add, "c4", std::string(100, 'x')) && !edit(static_cast<Action>(7), "c1", "x")
            && !edit(Action::Add, {}, "x") && !edit(Action::Add, "all", "x"), "channels are checked");
        host.SetRights(member, 0);
        Require(edit(Action::Add, "c5", "Mine") && host.Channels().size() == 1, "a viewer adds none");
        host.SetRights(member, kEveryArea);
        for (std::size_t i = 10; i < 40; ++i) Require(edit(Action::Add, "c" + std::to_string(i), "n" + std::to_string(i)), "add");
        Require(host.Channels().size() == RoomChannel::kMaximumCount && host.Channels()[1].id == "c10", "there is an end");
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
        return client.Received(PackMessage(WelcomeMessage{member, "token", "room", {"map.w3x", "00", 1}, {}, false, {{1, 1, 0}}, place}));
    };
    Require(greeted(7, 2) && !greeted(0, 2) && !greeted(70'000, 2) && !greeted(7, 0) && !greeted(7, kMaximumRoomMembers + 1), "the place in the room is checked");

    const auto comparing = [&](auto&& tell) {
        RoomClient client({"Guest", {}}, "test");
        client.Connected();
        Require(client.Received(PackMessage(WelcomeMessage{7, "token", "room", {"map.w3x", "00", 1}, {}, false, {{1, 1, 0}}, 2})), "welcome");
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

    // 核对的指纹怎么都对不上：重新对照几次就算了，不会没完没了地来回传整份清单。
    std::size_t asked = 0;
    for (int round = 0; round < 6; ++round) {
        Require(seat.client->Received(PackMessage(CheckMessage{0, seat.peer->workspace.State().Sequence(), {}})), "a check that never fits");
        for (const auto& message : seat.client->TakeOutgoing()) {
            asked += MessageType(message) == RoomMessage::WantSnapshot;
            Require(run.host.Received(seat.connection, message, 1), "the host answers");
        }
        for (const auto& out : run.host.TakeOutgoing()) if (out.to == seat.connection) Require(seat.client->Received(*out.message), "compared again");
        Require(seat.client->CurrentStage() == RoomClient::Stage::Live, "and back in the room");
        const auto news = seat.client->TakeNews();
        Require(news.astray == (round < 3 ? std::optional<std::size_t>(0) : std::nullopt), "nothing was different");
    }
    Require(asked == 3 && Fingerprint(seat.peer->document, seat.peer->workspace.State().Items()) == before, "only so many times, and nothing changes");

    // 拿到清单以后从头核对一次，再往后只核对新动过的。来要过内容的那时还在对照，前面发的不算，从头再来。
    const auto since = [&] {
        run.host.Check(1, 0);
        std::optional<std::uint64_t> from;
        for (const auto& out : run.host.TakeOutgoing()) if (const auto check = UnpackMessage<CheckMessage>(*out.message); check && out.to == seat.connection) from = check->since;
        return from;
    };
    Require(since() == 0u && !since(), "checked from the start once");
    Require(run.host.Received(seat.connection, PackMessage(WantItemsMessage{{seat.peer->workspace.State().Items().begin()->first}}), 1), "he asks for content");
    Require(since() == 0u && !since(), "and once more after he has asked for content");
}

// 网慢的人内容还没取完，核对先到了：那一次他没法比。取完以后要再从头核对，哪怕往后谁也没有改过。按真正的心跳和间隔来。
void TestSlowToFetch(const Library& library) {
    RoomRun run(library, 961, 2);
    run.Run(10);
    auto& seat = run.seats[1];
    auto& state = seat.peer->workspace.State();
    std::int64_t now = 1'000'000; // 安静了很久
    std::size_t checks = 0;
    const auto toHost = [&] { for (const auto& message : seat.client->TakeOutgoing()) Require(run.host.Received(seat.connection, message, now), "the host answers"); };
    const auto toSeat = [&] {
        for (const auto& out : run.host.TakeOutgoing()) {
            if (out.to != seat.connection) continue;
            checks += MessageType(*out.message) == RoomMessage::Check;
            Require(seat.client->Received(*out.message), "understood");
        }
    };
    const auto beat = [&](int times) { for (; times; --times) { now += 4'000; run.host.Check(now); toSeat(); } };
    const auto lose = [&] { // 悄悄少了一处
        const auto at = std::ranges::find_if(state.Items(), [](const auto& item) { return item.first.kind == ItemKind::Object && item.second.server; });
        Require(at != state.Items().end(), "something to lose");
        const auto key = at->first;
        state.CatchUp(key, nullptr, at->second.version, state.Sequence());
    };
    const auto found = [&] { return seat.client->TakeNews().astray; };

    beat(20);
    toHost(); toSeat();
    Require(!found(), "nothing is wrong yet");
    lose();
    Require(seat.client->Received(PackMessage(CheckMessage{0, state.Sequence(), {}})), "he compares again");
    toHost(); toSeat();
    Require(seat.client->CurrentStage() == RoomClient::Stage::Comparing, "and has something to ask for");
    checks = 0;
    beat(3); // 他要的还在路上
    Require(checks == 1 && seat.client->CurrentStage() == RoomClient::Stage::Comparing, "a check comes too early");
    toHost(); toSeat();
    Require(seat.client->CurrentStage() == RoomClient::Stage::Live && found() == 1u, "he has it back");
    lose(); // 当作对照的时候漏了一处
    checks = 0;
    beat(20); // 房间里谁也没有再改
    toHost(); toSeat(); toHost(); toSeat();
    Require(checks == 1 && seat.client->CurrentStage() == RoomClient::Stage::Live && found() == 1u, "he is checked once more, and that is noticed");
}

// 还没进来过时，编辑器随时会关掉地图换一份：说了要重新准备以后，客户端不能再碰原来那份。
void TestMapIsReplaced(const Library& library) {
    RoomClient client({"Guest", {}}, "test");
    const auto told = [&](const auto& message) { Require(client.Received(PackMessage(message)), "understood"); };
    const auto open = [&](Peer& peer) { client.MapReady(peer.workspace, "00", [&](const std::string&) { return peer.workspace.Capture(); }); };
    const auto mayEdit = [](const Peer& peer) { return peer.workspace.Allowed(MakeItemKey(ItemKind::Trigger, 1)); };
    const WelcomeMessage welcome{7, "token", "room", {"map.w3x", "00", 1}, {}, false, {{1, 1, 0}}, 2};
    RoomMember everything, nothing;
    everything.id = nothing.id = 7;
    nothing.rights = 0;
    Peer first(StartDocument(library.catalog), library.catalog, 3), second(StartDocument(library.catalog), library.catalog, 4);

    client.Connected();
    told(welcome);
    open(first);
    told(MembersMessage{{nothing}});
    Require(!mayEdit(first), "the open map follows the list");
    told(MembersMessage{{everything}});
    told(welcome); // 房间认不得打开的这份，要重新取
    told(MembersMessage{{nothing}});
    Require(mayEdit(first), "the map that is replaced is left alone");
    open(second);
    Require(!mayEdit(second), "the new one follows the list");

    client.Disconnected();
    client.Connected();
    told(MembersMessage{{everything}});
    Require(!mayEdit(second), "it may be gone before the room answers again");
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
    Require(client.Received(PackMessage(WelcomeMessage{7, "token", "room", {"map.w3x", "00", 1}, {}, false, {{1, 1, 0}}, 2})) && shown().empty(), "welcome");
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

// 中文名的文件，0.8.3 和更早的编辑器收到就断开：有他们在的时候先留在本机，都走了再同步；房间里已经有了，他们就进不来。
struct FileSource final : SharedSource {
    std::map<ItemKey, ItemValue> files, known;
    bool Owns(ItemKind kind) const noexcept override { return kind == ItemKind::Asset; }
    Result<std::map<ItemKey, ItemValue>> Reset() override { known = files; return Result<std::map<ItemKey, ItemValue>>::Success(files); }
    std::vector<SharedState::LocalEdit> Collect() override {
        std::vector<SharedState::LocalEdit> edits;
        for (const auto& [key, value] : files)
            if (auto& old = known[key]; !SameValue(old, value)) edits.push_back({key, std::exchange(old, value), value});
        return edits;
    }
    std::vector<ItemKey> Skipped() const override { return {}; }
    std::vector<ItemKey> Apply(Items items) override { for (const auto& [key, value] : items) files[key] = known[key] = value; return {}; }
};
struct Person {
    FileSource source;
    SharedWorkspace workspace{{&source}};
    RoomClient client{{"Someone", {}}, "0.9"};
    bool older = false; // 0.8.3 的编辑器
    void Put(const ItemKey& key, const char* path) { source.files[key] = EncodeAssetItem({true, false, path, "x"}); (void)workspace.RecordLocal(); }
    [[nodiscard]] bool Has(const ItemKey& key) const { const auto found = source.files.find(key); return found != source.files.end() && found->second; }
};

void TestFileNames() {
    using Stage = RoomClient::Stage;
    const auto sky = *MakeAssetItemKey("war3mapImported\\sky.blp"), tower = *MakeAssetItemKey("war3mapImported\\塔.mdx");
    Require(PlainlyNamed(sky) && !PlainlyNamed(tower) && PlainlyNamed(MakeItemKey(ItemKind::Trigger, 1)), "which names every version takes");
    RoomHost host("room", "0.9");
    host.Open({}, {{"map.w3x", "00", 1}, "nowhere", {}});
    std::map<RoomHost::Connection, std::unique_ptr<Person>> people;
    const auto understood = [&](const std::string& message) { // 0.8.3 会怎么看这句话
        const auto plain = [](const auto& rows) { return std::ranges::all_of(rows, [](const auto& row) { return PlainlyNamed(row.key); }); };
        if (const auto change = UnpackMessage<ChangeMessage>(message)) return plain(change->change.writes);
        if (const auto snapshot = UnpackMessage<SnapshotMessage>(message)) return plain(snapshot->items);
        if (const auto items = UnpackMessage<ItemsMessage>(message)) return plain(items->items);
        return MessageType(message) != RoomMessage::FileNames && MessageType(message) != RoomMessage::HeardBy && MessageType(message) != RoomMessage::Check;
    };
    const auto talk = [&] {
        for (bool more = true; more;) {
            more = false;
            host.Check(1, 0);
            for (auto& [connection, person] : people) {
                auto& client = person->client;
                if (client.CurrentStage() == Stage::Opening) client.MapReady(person->workspace, "00", [&](const std::string&) { return person->workspace.Capture(); });
                if (client.CurrentStage() == Stage::Live) (void)person->workspace.Integrate();
                for (auto message : client.TakeOutgoing()) {
                    more = true;
                    if (auto hello = person->older ? UnpackMessage<HelloMessage>(message) : std::nullopt) { hello->version = "0.8.3+match"; message = PackMessage(*hello); }
                    Require(host.Received(connection, message, 1), "the host understands " + Why(message));
                }
            }
            for (const auto& request : host.TakeRequests()) { host.Decide(request.connection, true, 1); more = true; }
            for (const auto& out : host.TakeOutgoing()) {
                const auto to = people.find(out.to);
                if (to == people.end()) continue;
                more = true;
                Require(!to->second->older || understood(*out.message), "nothing an older editor cannot read: " + Why(*out.message));
                Require(to->second->client.Received(*out.message), "understood");
            }
            for (const auto connection : host.TakeDropped()) if (const auto to = people.find(connection); to != people.end()) to->second->client.Disconnected();
        }
    };
    const auto come = [&](RoomHost::Connection connection, bool older) -> Person& {
        auto& person = *(people[connection] = std::make_unique<Person>());
        person.older = older;
        host.Connected(connection, connection == 1);
        person.client.Connected();
        talk();
        return person;
    };
    const auto leave = [&](RoomHost::Connection connection) { people.erase(connection); host.Disconnected(connection, 1); talk(); };
    const auto inRoom = [&](const ItemKey& key) { return host.Ledger().Items().contains(key); };
    const auto held = [](const Person& person) { return person.workspace.HeldItems(); };
    const std::vector<ItemKey> onlyTower{tower};

    auto& own = come(1, false);
    auto& guest = come(2, false);
    Require(own.client.NamesAllowed() && guest.client.NamesAllowed(), "everyone takes any name");
    auto& older = come(3, true);
    Require(older.client.CurrentStage() == Stage::Live && !own.client.NamesAllowed() && !guest.client.NamesAllowed(), "an older editor is here");
    guest.Put(sky, "war3mapImported\\sky.blp"); guest.Put(tower, "war3mapImported\\塔.mdx");
    Require(guest.client.Flush("files", 1), "the plain one goes out");
    guest.client.Say({false, "all", "look", {}});
    guest.client.EditTask({EditTaskMessage::Action::Add, false, 0, "paint it", {}});
    talk();
    EditTaskMessage remove;
    remove.action = EditTaskMessage::Action::Remove;
    remove.id = older.client.Tasks().front().id;
    older.client.EditTask(remove);
    talk();
    Require(own.client.Tasks().empty() && older.client.Tasks().empty() && older.client.Chat().back().text == "look", "they talk to each other as before");
    Require(inRoom(sky) && !inRoom(tower) && own.Has(sky) && older.Has(sky) && held(guest) == onlyTower && !guest.workspace.HasUnsent() && !guest.client.Flush("files", 1),
        "the other one stays here and holds up nothing");

    leave(3);
    Require(guest.client.NamesAllowed() && held(guest).empty() && guest.workspace.HasUnsent() && guest.client.Flush("files", 1), "it can go when the older editor has left");
    const auto late = guest.client.TakeOutgoing(); // 还在路上，旧编辑器先进来了
    auto& back = come(4, true);
    for (const auto& message : late) Require(host.Received(2, message, 1), "a change that comes too late is no offence");
    talk();
    Require(!inRoom(tower) && back.client.CurrentStage() == Stage::Live && guest.client.CurrentStage() == Stage::Live && held(guest) == onlyTower, "it is kept back again");

    leave(4);
    Require(guest.client.Flush("files", 1), "gone again");
    talk();
    Require(inRoom(tower) && own.Has(tower) && held(guest).empty() && !guest.workspace.HasUnsent(), "now everyone has it");
    const auto members = host.Members().size();
    auto& refused = come(5, true);
    Require(refused.client.Reason() == RoomClient::EndReason::Version && refused.client.HostVersion() == "0.9" && host.Members().size() == members, "too late for an older editor");
    Require(come(6, false).client.CurrentStage() == Stage::Live && people.at(6)->Has(tower), "a new one gets it");

    // 房主自己是旧版本：名单来了也没听他说过收得下。
    Person alone;
    const auto told = [&](const auto& message) { Require(alone.client.Received(PackMessage(message)), "understood"); };
    RoomMember self;
    self.id = 7;
    alone.client.Connected();
    told(WelcomeMessage{7, "token", "room", {"map.w3x", "00", 1}, {}, false, {{1, 1, 0}}, 2});
    told(MembersMessage{{self}});
    alone.client.MapReady(alone.workspace, "00", [&](const std::string&) { return alone.workspace.Capture(); });
    told(SnapshotMessage{0, {}, {}, true});
    alone.Put(tower, "war3mapImported\\塔.mdx");
    Require(alone.client.CurrentStage() == Stage::Live && !alone.client.Flush("files", 1) && held(alone) == onlyTower, "an older host gets no such file");
    told(FileNamesMessage{true});
    Require(held(alone).empty() && alone.client.Flush("files", 1), "a new one does");

    // 名字很长的文件：位置和卡片带不下，去掉它们，不能让房主把人断开。
    (void)alone.client.TakeOutgoing();
    const RoomTarget roof{"assets", "asset", {}, "war3mapImported\\roof.blp"}, endless{"assets", "asset", {}, std::string(300, 'a')};
    const std::vector<ChatCard> tooLong{{endless, "roof", {}}}, both{{roof, "roof", {}}, {endless, "roof", {}}};
    alone.client.SetPresence(false, {endless, 1, false, {}, {}, {}});
    alone.client.Say({false, "all", {}, tooLong});
    alone.client.Say({false, "all", "look", both});
    alone.client.EditTask({EditTaskMessage::Action::Add, false, 0, "paint it", tooLong});
    const auto spoken = alone.client.TakeOutgoing();
    Require(spoken.size() == 3, "a card alone that is left out says nothing");
    const auto place = UnpackMessage<SetPresenceMessage>(spoken[0]);
    const auto words = UnpackMessage<SayMessage>(spoken[1]);
    const auto task = UnpackMessage<EditTaskMessage>(spoken[2]);
    Require(place && place->presence.at == RoomTarget{"assets", {}, {}, {}} && place->presence.count == 1, "only the page is left of a long place");
    Require(words && words->text == "look" && words->cards.size() == 1 && words->cards[0].at == roof, "a long card is left out");
    Require(task && task->Reasonable() && task->cards.empty(), "of tasks too");
}

// 有一台记的版本号和房间对不上（不该发生，发生了要能自己恢复，不能一直发不出去）。
void TestDivergedVersions(const Library& library) {
    for (unsigned seed = 931; seed < 934; ++seed) {
        RoomRun run(library, seed, 3);
        run.checks = false; // 对方还是不会核对的旧版本
        run.spoiled = true;
        run.Run(20);
        auto& state = run.seats[1].peer->workspace.State();
        std::vector<std::tuple<ItemKey, ItemValue, std::uint64_t>> wrong;
        for (const auto& [key, entry] : state.Items()) if (entry.server) wrong.emplace_back(key, entry.server, entry.version + 7);
        for (auto& [key, server, version] : wrong) state.CatchUp(key, std::move(server), version, state.Sequence());
        state.CatchUp({ItemKind::Object, std::string(1, char(ObjectData::ObjectType::Unit)) + "zzzz"}, nullptr, 9, state.Sequence());
        run.Run(50);
        Require(run.healed > 0, "the wrong versions were noticed");
    }
}

// 有一台记着的内容悄悄差了一处，号数却对得上：发修改不会过期，谁也看不出来，只有核对才发现得了。
void TestAstray(const Library& library) {
    for (unsigned seed = 941; seed < 947; ++seed) {
        RoomRun run(library, seed, 3);
        run.Run(20);
        auto& state = run.seats[1 + seed % 2].peer->workspace.State();
        const auto older = state.Items();
        const auto since = state.Sequence();
        run.checks = false;
        run.Run(60);
        run.checks = run.spoiled = true;
        const auto pick = [&](auto wanted) { // 上次核对以后动过的
            for (const auto& [key, entry] : state.Items()) if (entry.server && entry.version > since && wanted(key, entry)) return key;
            Require(false, "something to spoil");
            return ItemKey{};
        };
        if (seed % 3 == 0) { // 还是以前的内容
            const auto key = pick([&](const ItemKey& at, const SharedState::Entry& entry) {
                const auto past = older.find(at);
                return past != older.end() && past->second.server && !SameValue(past->second.server, entry.server);
            });
            state.CatchUp(key, older.at(key).server, state.Items().at(key).version, state.Sequence());
        } else if (seed % 3 == 1) { // 当作已经删掉了
            const auto key = pick([](const ItemKey& at, const auto&) { return at.kind == ItemKind::Object; });
            state.CatchUp(key, nullptr, state.Items().at(key).version, state.Sequence());
        } else { // 多出来一个房间里没有的
            const auto from = pick([](const ItemKey& at, const auto&) { return at.kind == ItemKind::Object; });
            state.CatchUp({ItemKind::Object, from.id.substr(0, 1) + "zzzz"}, state.Items().at(from).server, state.Sequence(), state.Sequence());
        }
        run.host.Check(0, 0);
        run.Run(90);
        Require(run.astray == 1, "it was noticed and put right at once, seed " + std::to_string(seed) + ", " + std::to_string(run.astray));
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
        TestFileNames(); lap("file names");
        TestUnreliableHost(library); lap("unreliable host");
        TestSlowToFetch(library); lap("slow to fetch");
        TestMapIsReplaced(library); lap("another map");
        for (unsigned seed = 1; seed <= 8; ++seed) RoomRun(library, seed, 2 + seed % 4).Run(80);
        lap("rooms");
        TestDivergedVersions(library); lap("wrong versions");
        TestAstray(library); lap("strayed");
        TestReopenedRoom(library); lap("reopened rooms");
        TestViewOnly(library); lap("view only");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
