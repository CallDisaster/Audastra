"""中转服务器的自测：python -m unittest tools/relay/test_audastra_relay.py"""
import asyncio
import contextlib
import os
import socket
import subprocess
import sys
import time
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import audastra_relay as relay  # noqa: E402

ROOM, OTHER, OWNER = b"r" * 16, b"x" * 16, b"o" * 16


@contextlib.contextmanager
def stopped_clock():
    """服务器的钟停住：只放行已经攒下的，和这台电脑忙不忙没有关系。"""
    real, now = relay.time, relay.time.monotonic()
    relay.time = types.SimpleNamespace(monotonic=lambda: now)
    try:
        yield
    finally:
        relay.time = real


class RelayTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.relay = relay.Relay(rooms=2, guests=2, per_address=9)
        self.server = await asyncio.start_server(self.relay.serve, "127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]
        self.open = []

    async def asyncTearDown(self):
        for writer in self.open:
            writer.close()
        self.server.close()
        await asyncio.sleep(0.05)

    async def dial(self, kind, key, owner=b"\0" * 16, rank=0):
        reader, writer = await asyncio.open_connection("127.0.0.1", self.port)
        self.open.append(writer)
        writer.write(relay.MAGIC + bytes([kind]) + key + owner + rank.to_bytes(8, "little"))
        return reader, writer

    async def word(self, reader, count=1):
        return await asyncio.wait_for(reader.readexactly(count), 3)

    async def host(self, room=ROOM, owner=OWNER, rank=5):
        reader, writer = await self.dial(1, room, owner, rank)
        self.assertEqual(await self.word(reader), relay.READY)
        return reader, writer

    async def meet(self, control):
        guest = await self.dial(2, ROOM)
        knock = await self.word(control[0], 17)
        self.assertEqual(knock[:1], relay.KNOCK)
        door = await self.dial(3, knock[1:])
        self.assertEqual(await self.word(guest[0]), relay.OPEN)
        self.assertEqual(await self.word(door[0]), relay.OPEN)
        return guest, door

    async def test_bytes_pass_both_ways_and_the_end_is_heard(self):
        guest, door = await self.meet(await self.host())
        data = os.urandom(3 * 1024 * 1024)
        door[1].write(data)
        guest[1].write(b"hello")
        self.assertEqual(await self.word(guest[0], len(data)), data)
        self.assertEqual(await self.word(door[0], 5), b"hello")
        door[1].write(b"bye")
        door[1].close()
        self.assertEqual(await asyncio.wait_for(guest[0].read(), 3), b"bye")

    async def test_rooms_are_separate_and_unknown_rooms_are_refused(self):
        await self.host()
        reader, _ = await self.dial(2, OTHER)
        self.assertEqual(await self.word(reader), relay.NONE)
        reader, _ = await self.dial(3, b"t" * 16)
        self.assertEqual(await self.word(reader), relay.NONE)

    async def test_only_the_owner_can_take_a_room_back(self):
        _, writer = await self.host()
        writer.close()
        await asyncio.sleep(0.1)
        reader, _ = await self.dial(2, ROOM)
        self.assertEqual(await self.word(reader), relay.NONE)  # 房主不在
        reader, _ = await self.dial(1, ROOM, b"z" * 16)
        self.assertEqual(await self.word(reader), relay.FULL)
        await self.meet(await self.host())

    async def test_a_new_registration_replaces_the_old_one(self):
        old = await self.host()
        control = await self.host()
        self.assertEqual(await asyncio.wait_for(old[0].read(), 3), b"")
        await self.meet(control)

    async def test_whoever_took_over_last_keeps_the_room(self):
        old = await self.host()
        heir = await self.host(rank=1 << 40)
        self.assertEqual(await asyncio.wait_for(old[0].read(), 3), b"")
        reader, _ = await self.dial(1, ROOM, OWNER, 5)
        self.assertEqual(await self.word(reader), relay.TAKEN)
        await self.meet(heir)
        heir[1].close()
        await asyncio.sleep(0.1)
        await self.meet(await self.host())  # 接手的人走了，原来的又可以登记

    async def test_limits(self):
        control = await self.host()
        await self.meet(control)
        await self.meet(control)
        reader, _ = await self.dial(2, ROOM)
        self.assertEqual(await self.word(reader), relay.FULL)  # 这个房间满了
        await self.host(OTHER)
        reader, _ = await self.dial(1, b"n" * 16, OWNER)
        self.assertEqual(await self.word(reader), relay.FULL)  # 房间太多
        for _ in range(4):
            reader, writer = await self.dial(9, ROOM)
        self.assertIn(await asyncio.wait_for(reader.read(), 3), (b"", relay.FULL))

    async def test_nobody_comes_to_the_door(self):
        relay.WAIT_SECONDS, saved = 0.2, relay.WAIT_SECONDS
        try:
            control = await self.host()
            reader, _ = await self.dial(2, ROOM)
            knock = await self.word(control[0], 17)
            self.assertEqual(await asyncio.wait_for(reader.read(), 3), b"")
            late, _ = await self.dial(3, knock[1:])
            self.assertEqual(await self.word(late), relay.NONE)
        finally:
            relay.WAIT_SECONDS = saved

    async def test_stopping_in_the_middle_of_a_pair_is_quiet(self):
        """正在转发时停掉服务：几条连接一起取消，日志里不该冒出“状态不对”的异常。"""
        await self.meet(await self.host())
        serving = [task for task in asyncio.all_tasks() if task.get_coro().__qualname__ == "Relay.serve"]
        self.assertEqual(len(serving), 3)
        for task in serving:
            task.cancel()
        ends = await asyncio.gather(*serving, return_exceptions=True)
        self.assertEqual([end for end in ends if isinstance(end, Exception)], [])

    async def test_the_host_comes_at_the_last_moment(self):
        control = await self.host()
        real = asyncio.wait_for

        async def late(waited, seconds):
            if isinstance(waited, asyncio.Future) and not isinstance(waited, asyncio.Task):
                await waited
                raise asyncio.TimeoutError  # 时间到和有人来接是同一刻
            return await real(waited, seconds)

        relay.asyncio.wait_for = late
        try:
            guest, door = await self.meet(control)
            guest[1].write(b"hello")
            self.assertEqual(await self.word(door[0], 5), b"hello")
        finally:
            relay.asyncio.wait_for = real

    async def test_the_rate_is_kept(self):
        self.relay.room_rate = 200 * 1024
        guest, door = await self.meet(await self.host())
        begin = asyncio.get_running_loop().time()
        door[1].write(b"x" * (700 * 1024))
        await asyncio.wait_for(guest[0].readexactly(700 * 1024), 10)
        spent = asyncio.get_running_loop().time() - begin
        self.assertGreater(spent, 1.0)  # 先放行攒下的 400 KB，其余 300 KB 要一秒多

    async def test_nonsense_is_dropped(self):
        reader, writer = await asyncio.open_connection("127.0.0.1", self.port)
        writer.write(b"GET / HTTP/1.1\r\nHost: somewhere.example\r\n\r\n")
        self.assertEqual(await asyncio.wait_for(reader.read(), 3), b"")
        writer.close()


class Speaker(asyncio.DatagramProtocol):
    """一个 UDP 地址，收到的放进队列。"""

    def __init__(self):
        self.heard = asyncio.Queue()
        self.transport = None

    def connection_made(self, transport):
        self.transport = transport
        transport.get_extra_info("socket").setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)

    def datagram_received(self, data, address):
        self.heard.put_nowait(data)

    def say(self, data):
        self.transport.sendto(data)

    async def hear(self, seconds=2.0):
        try:
            return await asyncio.wait_for(self.heard.get(), seconds)
        except asyncio.TimeoutError:
            return None

    async def count(self):
        """把陆续到的都收下，数一数。"""
        got = 0
        while await self.hear(0.5):
            got += 1
        return got


class PacketTests(unittest.IsolatedAsyncioTestCase):
    READY = 1

    async def asyncSetUp(self):
        self.relay = relay.Relay(rooms=2, guests=2)
        self.doors = await relay.open_packets(self.relay, "127.0.0.1", 0)
        self.port = self.doors[0].get_extra_info("sockname")[1]
        self.speakers = []

    async def asyncTearDown(self):
        for one in self.speakers:
            one.transport.close()
        for door in self.doors:
            door.close()
        await asyncio.sleep(0.02)

    async def speaker(self):
        _, one = await asyncio.get_running_loop().create_datagram_endpoint(Speaker, remote_addr=("127.0.0.1", self.port))
        self.speakers.append(one)
        return one

    @staticmethod
    def place(one):
        address = one.transport.get_extra_info("sockname")
        return bytes(byte ^ 0xFF for byte in b"\0" * 10 + b"\xff\xff\x7f\0\0\x01" + address[1].to_bytes(2, "little"))

    async def register(self, one, room=ROOM, owner=OWNER, cookie=b"\0" * 8, rank=5):
        one.say(b"\xb0" + room + owner + rank.to_bytes(8, "little") + cookie)
        answer = await one.hear()
        self.assertEqual((len(answer), answer[0], answer[10:]), (28, 0xB1, self.place(one)))
        return answer[1], answer[2:10]

    async def host(self, room=ROOM, owner=OWNER, rank=5):
        one = await self.speaker()
        known = {key: len(value.hosts) for key, value in self.relay.rooms.items()}
        result, cookie = await self.register(one, room, owner, rank=rank)
        self.assertEqual((result, {key: len(value.hosts) for key, value in self.relay.rooms.items()}), (0, known))  # 还没证明自己在那里
        self.assertEqual((await self.register(one, room, owner, cookie, rank))[0], self.READY)
        return one

    async def test_a_guest_and_the_host_talk(self):
        host, guest, token = await self.host(), await self.speaker(), b"t" * 16
        guest.say(b"\xb4" + token + b"too early")
        guest.say(b"\xb2" + ROOM + token + b"hello")
        self.assertEqual(await host.hear(), b"\xb3" + token + self.place(guest) + b"hello")
        host.say(b"\xb4" + token + b"welcome")
        self.assertEqual(await guest.hear(), b"\xb4" + token + b"welcome")
        guest.say(b"\xb4" + token + b"x" * 1200)
        self.assertEqual(await host.hear(), b"\xb4" + token + b"x" * 1200)
        stranger = await self.speaker()
        stranger.say(b"\xb4" + token + b"let me in")
        self.assertIsNone(await guest.hear(0.1))
        self.assertIsNone(await host.hear(0.1))

    async def test_the_guest_and_the_host_move(self):
        host, guest, token = await self.host(), await self.speaker(), b"t" * 16
        guest.say(b"\xb2" + ROOM + token + b"hello")
        self.assertIsNotNone(await host.hear())
        moved = await self.speaker()
        moved.say(b"\xb2" + ROOM + token + b"hello")
        self.assertEqual((await host.hear())[17:35], self.place(moved))
        host.say(b"\xb4" + token + b"there")
        self.assertEqual(await moved.hear(), b"\xb4" + token + b"there")
        second = await self.host()  # 房主有两块网卡，或者换了地址：敲门两边都给，话跟着正在说的那个
        moved.say(b"\xb4" + token + b"one")
        self.assertEqual(await host.hear(), b"\xb4" + token + b"one")
        moved.say(b"\xb2" + ROOM + token + b"hello")
        self.assertIsNotNone(await host.hear())
        self.assertIsNotNone(await second.hear())
        second.say(b"\xb4" + token + b"also here")
        self.assertEqual(await moved.hear(), b"\xb4" + token + b"also here")
        moved.say(b"\xb4" + token + b"two")
        self.assertEqual(await host.hear(), b"\xb4" + token + b"two")
        relay.SETTLED_SECONDS, saved = 0.1, relay.SETTLED_SECONDS
        try:
            await asyncio.sleep(0.15)
            second.say(b"\xb4" + token + b"only me now")
            self.assertIsNotNone(await moved.hear())
            moved.say(b"\xb4" + token + b"three")
            self.assertEqual(await second.hear(), b"\xb4" + token + b"three")
        finally:
            relay.SETTLED_SECONDS = saved

    async def test_rooms_belong_to_their_owner_and_both_doors_share_them(self):
        await self.host()
        thief = await self.speaker()
        cookie = (await self.register(thief, owner=b"z" * 16))[1]
        self.assertEqual((await self.register(thief, owner=b"z" * 16, cookie=cookie))[0], 2)
        self.assertEqual(len(self.relay.rooms[ROOM].hosts), 1)
        await self.host(OTHER)
        cookie = (await self.register(thief, b"n" * 16))[1]
        self.assertEqual((await self.register(thief, b"n" * 16, cookie=cookie))[0], 2)  # 房间满了
        server = await asyncio.start_server(self.relay.serve, "127.0.0.1", 0)
        for owner, word in ((OWNER, relay.READY), (b"z" * 16, relay.FULL)):
            reader, writer = await asyncio.open_connection("127.0.0.1", server.sockets[0].getsockname()[1])
            writer.write(relay.MAGIC + b"\x01" + ROOM + owner + (5).to_bytes(8, "little"))
            self.assertEqual(await asyncio.wait_for(reader.readexactly(1), 3), word)
            writer.close()
        server.close()

    async def test_guests_find_whoever_took_over_last(self):
        old, guest, token = await self.host(), await self.speaker(), b"t" * 16
        guest.say(b"\xb2" + ROOM + token + b"hello")
        self.assertIsNotNone(await old.hear())
        heir = await self.host(rank=6)
        cookie = (await self.register(old))[1]
        self.assertEqual((await self.register(old, cookie=cookie))[0], 3)
        guest.say(b"\xb2" + ROOM + token + b"hello")
        self.assertIsNotNone(await heir.hear())
        self.assertIsNone(await old.hear(0.1))
        heir.say(b"\xb4" + token + b"welcome")
        self.assertEqual(await guest.hear(), b"\xb4" + token + b"welcome")
        relay.HERE_SECONDS, saved = 0.05, relay.HERE_SECONDS
        try:
            await asyncio.sleep(0.1)
            self.assertEqual((await self.register(old, cookie=cookie))[0], 1)  # 接手的人不见了
        finally:
            relay.HERE_SECONDS = saved

    async def test_limits_and_old_things_go_away(self):
        host = await self.host()
        guests = [await self.speaker() for _ in range(3)]
        for number, guest in enumerate(guests):
            guest.say(b"\xb2" + ROOM + bytes([number]) * 16 + b"hello")
            self.assertIsNotNone(await host.hear())
        self.assertEqual(sorted(self.relay.tokens), [bytes([1]) * 16, bytes([2]) * 16])  # 最久没说话的让出来
        host.say(b"\xb4" + bytes([0]) * 16 + b"gone")
        self.assertIsNone(await guests[0].hear(0.1))
        for junk in (b"", b"\xb0", b"\xb2" + ROOM + b"t" * 16, b"\xb4" + b"u" * 17, b"\xb2" + ROOM + b"t" * 16 + b"x" * 600, b"\x01" + os.urandom(900)):
            guests[0].say(junk)
        self.assertIsNone(await guests[0].hear(0.1))
        guests[0].say(b"\xb2" + b"u" * 16 + b"t" * 16 + b"hello")
        self.assertEqual(await guests[0].hear(), b"\xb6" + b"t" * 16)  # 没有这个房间
        self.assertIsNone(await host.hear(0.1))
        relay.HERE_SECONDS, saved = 0.05, relay.HERE_SECONDS
        try:
            await asyncio.sleep(0.1)
            guests[1].say(b"\xb2" + ROOM + bytes([1]) * 16 + b"hello")
            self.assertIsNone(await host.hear(0.1))
        finally:
            relay.HERE_SECONDS = saved

    async def test_the_rate_is_kept(self):
        self.relay.room_rate = 50 * 1024
        host, guest, token = await self.host(), await self.speaker(), b"t" * 16
        guest.say(b"\xb2" + ROOM + token + b"hello")
        self.assertIsNotNone(await host.hear())
        with stopped_clock():
            for _ in range(200):
                guest.say(b"\xb4" + token + b"x" * 1000)
                await asyncio.sleep(0)
            self.assertIn(await host.count(), range(95, 101))  # 攒下的 100 KB 放行，其余丢掉

    async def test_an_address_gets_only_so_many_rooms(self):
        self.relay.limits, self.relay.rooms_per_address = (50, 2, 48), 3
        for number in range(3):
            await self.host(bytes([number]) * 16)
        one = await self.speaker()
        cookie = (await self.register(one, b"n" * 16))[1]
        self.assertEqual((await self.register(one, b"n" * 16, cookie=cookie))[0], 2)
        self.assertEqual((await self.register(one, bytes([1]) * 16, cookie=cookie))[0], self.READY)  # 已经有的不受影响
        relay.HERE_SECONDS, relay.KEEP_SECONDS, saved = 0.0, 0.0, (relay.HERE_SECONDS, relay.KEEP_SECONDS)
        try:
            for _ in range(2):
                await asyncio.sleep(0.02)
                self.relay.swept = 0.0
                self.relay._forget_old_rooms()
            self.assertEqual((self.relay.rooms, self.relay.homes, self.relay.tokens), ({}, {}, {}))
        finally:
            relay.HERE_SECONDS, relay.KEEP_SECONDS = saved
        self.assertEqual((await self.register(one, b"n" * 16, cookie=cookie))[0], self.READY)

    def test_neighbours_in_one_ipv6_network_count_as_one(self):
        home = relay.Relay.home
        self.assertEqual(home("2001:db8::1"), home("2001:db8::ffff:1%3"))
        self.assertNotEqual(home("2001:db8::1"), home("2001:db8:0:1::1"))
        self.assertNotEqual(home("192.0.2.1"), home("192.0.2.2"))


class IntroductionTests(PacketTests):
    """只握手：带招呼和回答，别的一概不传。继承来的登记和换人的测试在这里同样要过。"""

    READY = 4
    KNOCK, REPLY = b"\xa1" + b"k" * 296, b"\xa2" + b"a" * 296

    async def asyncSetUp(self):
        await super().asyncSetUp()
        self.relay.carries = False

    # 这几项测的是传内容，只握手的服务器不做。
    test_a_guest_and_the_host_talk = test_the_guest_and_the_host_move = test_guests_find_whoever_took_over_last = None
    test_limits_and_old_things_go_away = test_the_rate_is_kept = None

    async def test_only_greetings_pass(self):
        host, guest, token = await self.host(), await self.speaker(), b"t" * 16
        for wrong in (b"hello", b"\xa3" + self.KNOCK[1:], self.KNOCK + b"x", self.KNOCK[:-1]):
            guest.say(b"\xb2" + ROOM + token + wrong)
        self.assertIsNone(await host.hear(0.1))
        guest.say(b"\xb2" + ROOM + token + self.KNOCK)
        self.assertEqual(await host.hear(), b"\xb3" + token + self.place(guest) + self.KNOCK)
        for wrong in (b"welcome", b"\xa3" + self.REPLY[1:], self.REPLY + b"x", b"x" * 1200):
            host.say(b"\xb4" + token + wrong)
        self.assertIsNone(await guest.hear(0.1))
        for _ in range(9):
            host.say(b"\xb4" + token + self.REPLY)
        for _ in range(4):
            self.assertEqual(await guest.hear(), b"\xb5" + token + self.REPLY)
        self.assertIsNone(await guest.hear(0.1))  # 敲一次门，最多四个回答
        for text in (self.KNOCK, self.REPLY, b"x" * 1200):
            guest.say(b"\xb4" + token + text)
        self.assertIsNone(await host.hear(0.1))

    async def test_knocking_has_a_limit(self):
        host, guest, token = await self.host(), await self.speaker(), b"t" * 16
        with stopped_clock():
            for _ in range(60):
                guest.say(b"\xb2" + ROOM + token + self.KNOCK)
                await asyncio.sleep(0)
            self.assertEqual(await host.count(), 16)

    async def test_new_names_do_not_help(self):
        self.relay.room_rate = relay.read_options(["--handshake-only"]).room_kbps * 1024
        with stopped_clock():
            host, guest = await self.host(), await self.speaker()
            for number in range(1000):
                guest.say(b"\xb2" + ROOM + number.to_bytes(16, "little") + self.KNOCK)
                if number % 20 == 0:
                    await asyncio.sleep(0.001)
            self.assertIn(await host.count(), range(380, 395))  # 两秒的量 128 KB

    async def test_no_such_room(self):
        guest = await self.speaker()
        guest.say(b"\xb2" + ROOM + b"t" * 16 + self.KNOCK)
        self.assertEqual(await guest.hear(), b"\xb6" + b"t" * 16)

    async def test_the_newest_host_is_asked(self):
        old, guest, token = await self.host(), await self.speaker(), b"t" * 16
        heir = await self.host(rank=6)
        guest.say(b"\xb2" + ROOM + token + self.KNOCK)
        self.assertIsNotNone(await heir.hear())
        self.assertIsNone(await old.hear(0.1))
        old.say(b"\xb4" + token + self.REPLY)
        self.assertIsNone(await guest.hear(0.1))


class ProgramTests(unittest.TestCase):
    """真的把程序开起来：用的是它自己选的事件循环。"""

    def start(self, *options):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as free:
            free.bind(("127.0.0.1", 0))
            self.address = free.getsockname()
        program = subprocess.Popen([sys.executable, "-B", relay.__file__, "--host", "127.0.0.1", "--port", str(self.address[1]), *options],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.addCleanup(program.wait)
        self.addCleanup(program.kill)

    def register(self, room, seconds=1.0):
        """登记一个房间，返回套接字和结果；没有回音时结果为 None。"""
        one = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(one.close)
        one.settimeout(0.2)
        cookie, end = b"\0" * 8, time.monotonic() + seconds
        while time.monotonic() < end:
            one.sendto(b"\xb0" + room + OWNER + (1).to_bytes(8, "little") + cookie, self.address)
            try:
                answer = one.recvfrom(2000)[0]
            except OSError:  # 还没开始听，或者没有回音
                time.sleep(0.05)
                continue
            if answer[1]:
                return one, answer[1]
            cookie = answer[2:10]
        return one, None

    def knock_at_a_closed_door(self):
        for number in range(20):
            host, result = self.register(bytes([number]) * 16, 60.0 if number == 0 else 3.0)  # 第一个要等程序开起来
            self.assertIn(result, (1, 4), number)  # 前面那些房主都关了，新的照样登记得上
            host.close()
            guest = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.addCleanup(guest.close)
            for _ in range(3):
                guest.sendto(b"\xb2" + bytes([number]) * 16 + b"t" * 16 + b"\xa1" + b"k" * 296, self.address)
            time.sleep(0.02)

    def test_a_host_who_is_gone_does_not_stop_the_introductions(self):
        self.start("--handshake-only")
        self.knock_at_a_closed_door()

    def test_nor_the_relay_and_many_connections_do_not_either(self):
        self.start("--per-address", "5000")
        self.knock_at_a_closed_door()
        crowd = []
        for _ in range(700):
            one = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.addCleanup(one.close)
            one.settimeout(5)
            try:
                one.connect(self.address)
            except OSError:
                pass  # 来得太快，没排上
            crowd.append(one)
        self.assertIn(self.register(b"z" * 16, 5.0)[1], (1, 4))

    def test_the_usual_limits(self):
        def usual(*options):
            given = relay.read_options(list(options))
            return given.rooms, given.room_kbps, given.total_kbps
        self.assertEqual(usual("--handshake-only"), (5000, 64, 512))
        self.assertEqual(usual("--handshake-only", "--room-kbps", "0", "--total-kbps", "9", "--rooms", "7"), (7, 0, 9))
        self.assertEqual(usual(), (200, 0, 0))


if __name__ == "__main__":
    unittest.main()
