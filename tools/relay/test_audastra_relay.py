"""中转服务器的自测：python -m unittest tools/relay/test_audastra_relay.py"""
import asyncio
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import audastra_relay as relay  # noqa: E402

ROOM, OTHER, OWNER = b"r" * 16, b"x" * 16, b"o" * 16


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

    async def dial(self, kind, key, owner=b"\0" * 16):
        reader, writer = await asyncio.open_connection("127.0.0.1", self.port)
        self.open.append(writer)
        writer.write(relay.MAGIC + bytes([kind]) + key + owner)
        return reader, writer

    async def word(self, reader, count=1):
        return await asyncio.wait_for(reader.readexactly(count), 3)

    async def host(self, room=ROOM, owner=OWNER):
        reader, writer = await self.dial(1, room, owner)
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


if __name__ == "__main__":
    unittest.main()
