#!/usr/bin/env python3
"""Audastra 联机中转：替没有公网地址的两台电脑转发数据。

两边的内容从头到尾由编辑器自己加密，这里看不到。看得到的是房间号的摘要、两边的网络地址和流量大小，只在内存里
用来限制数量，不写磁盘也不写进日志。放到公网上时用普通账号运行，并设好 --room-kbps 和 --total-kbps。
只用 Python 3.8 以上的标准库：python3 audastra_relay.py --port 47900

约定（见 src/QtCollab/RoomRelay.h）：
  连上以后先发 38 字节：b"AUDR"、版本 1、种类、16 字节 key、16 字节 owner。
  种类 1（房主登记）：key 是房间摘要，owner 是他自己留的随机数。答 b"R"；有人来时发 b"G" + 16 字节凭据；
      每 20 秒发 b"P"，对方答 b"P"。断开后给同一个 owner 留两分钟。
  种类 2（来宾）：key 是房间摘要。房主来接以后答 b"O"，从这里开始是两边的数据；没有这个房间答 b"N"。
  种类 3（房主来接）：key 是凭据。接通后同样答 b"O"。
  人满或太频繁答 b"F"。
"""
import argparse
import asyncio
import collections
import logging
import secrets
import time

HELLO = 38
MAGIC = b"AUDR\x01"
READY, KNOCK, PING, OPEN, NONE, FULL = b"R", b"G", b"P", b"O", b"N", b"F"
HELLO_SECONDS, WAIT_SECONDS, PING_SECONDS, QUIET_SECONDS, KEEP_SECONDS = 5, 10, 20, 60, 120
CHUNK = 64 * 1024
log = logging.getLogger("audastra-relay")


class Rate:
    """按每秒多少字节放行；最多攒两秒的量。"""

    def __init__(self, per_second):
        self.per_second = per_second
        self.saved = per_second * 2.0
        self.at = time.monotonic()

    async def take(self, count):
        if not self.per_second:
            return
        now = time.monotonic()
        self.saved = min(self.per_second * 2.0, self.saved + (now - self.at) * self.per_second)
        self.at = now
        self.saved -= count
        if self.saved < 0:
            await asyncio.sleep(-self.saved / self.per_second)


class Room:
    def __init__(self, owner, per_second):
        self.owner = owner
        self.writer = None
        self.gone_at = None
        self.pairs = 0
        self.rate = Rate(per_second)


class Relay:
    def __init__(self, rooms=200, guests=32, per_address=48, room_rate=0, total_rate=0):
        self.limits = (rooms, guests, per_address)
        self.room_rate = room_rate
        self.total = Rate(total_rate)
        self.rooms = {}
        self.waiting = {}
        self.addresses = collections.Counter()
        self.bytes = 0

    async def serve(self, reader, writer):
        address = (writer.get_extra_info("peername") or ("?",))[0]
        self.addresses[address] += 1
        try:
            if self.addresses[address] > self.limits[2]:
                await self._say(writer, FULL)
                return
            hello = await asyncio.wait_for(reader.readexactly(HELLO), HELLO_SECONDS)
            if not hello.startswith(MAGIC):
                return
            kind, key, owner = hello[5], hello[6:22], hello[22:38]
            if kind == 1:
                await self._host(reader, writer, key, owner)
            elif kind == 2:
                await self._guest(reader, writer, key)
            elif kind == 3:
                await self._accept(reader, writer, key)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, ConnectionError, OSError):
            pass
        finally:
            self.addresses[address] -= 1
            if not self.addresses[address]:
                del self.addresses[address]
            writer.close()

    @staticmethod
    async def _say(writer, word):
        writer.write(word)
        await asyncio.wait_for(writer.drain(), HELLO_SECONDS)

    def _forget_old_rooms(self):
        now = time.monotonic()
        for key in [key for key, room in self.rooms.items() if room.gone_at and now - room.gone_at > KEEP_SECONDS]:
            del self.rooms[key]

    async def _host(self, reader, writer, key, owner):
        self._forget_old_rooms()
        room = self.rooms.get(key)
        if room is None:
            if len(self.rooms) >= self.limits[0]:
                await self._say(writer, FULL)
                return
            room = self.rooms[key] = Room(owner, self.room_rate)
        elif not secrets.compare_digest(room.owner, owner):
            await self._say(writer, FULL)
            return
        if room.writer:
            room.writer.close()  # 房主换了网络重新登记，旧的那条还没断
        room.writer, room.gone_at = writer, None
        log.info("rooms %d", len(self.rooms))
        try:
            await self._say(writer, READY)
            quiet = 0
            while True:
                try:
                    if not await asyncio.wait_for(reader.read(256), PING_SECONDS):
                        return
                    quiet = 0
                except asyncio.TimeoutError:
                    quiet += PING_SECONDS
                    if quiet >= QUIET_SECONDS:
                        return
                    await self._say(writer, PING)
        finally:
            if room.writer is writer:
                room.writer, room.gone_at = None, time.monotonic()

    async def _guest(self, reader, writer, key):
        room = self.rooms.get(key)
        if room is None or room.writer is None:
            await self._say(writer, NONE)
            return
        if room.pairs >= self.limits[1]:
            await self._say(writer, FULL)
            return
        token = secrets.token_bytes(16)
        met = asyncio.get_running_loop().create_future()
        self.waiting[token] = (room, met)
        room.pairs += 1
        try:
            await self._say(room.writer, KNOCK + token)
            try:
                other_reader, other_writer, done = await asyncio.wait_for(met, WAIT_SECONDS)
            except asyncio.TimeoutError:
                if met.cancelled() or not met.done():
                    raise
                other_reader, other_writer, done = met.result()  # 房主在最后一刻接了：已经交过来的那条不能丢下
            try:
                await self._say(writer, OPEN)
                await self._say(other_writer, OPEN)
                await self._join(room, (reader, writer), (other_reader, other_writer))
            finally:
                done.set_result(None)
        finally:
            self.waiting.pop(token, None)
            room.pairs -= 1

    async def _accept(self, reader, writer, token):
        room, met = self.waiting.pop(token, (None, None))
        if met is None or met.done():
            await self._say(writer, NONE)
            return
        done = asyncio.get_running_loop().create_future()
        met.set_result((reader, writer, done))
        await done

    async def _join(self, room, left, right):
        async def pump(source, target):
            try:
                while True:
                    data = await asyncio.wait_for(source.read(CHUNK), QUIET_SECONDS)
                    if not data:
                        return
                    self.bytes += len(data)
                    await room.rate.take(len(data))
                    await self.total.take(len(data))
                    target.write(data)
                    await target.drain()
            except (asyncio.TimeoutError, ConnectionError, OSError):
                pass

        ways = [asyncio.ensure_future(pump(left[0], right[1])), asyncio.ensure_future(pump(right[0], left[1]))]
        try:
            # 一边断开就两边都断开；close 会先把还没发完的发完。
            await asyncio.wait(ways, return_when=asyncio.FIRST_COMPLETED)
        finally:
            for way in ways:
                way.cancel()
            left[1].close()
            right[1].close()


async def main():
    parser = argparse.ArgumentParser(description="Audastra 联机中转")
    parser.add_argument("--host", default=None, help="监听的地址，默认全部")
    parser.add_argument("--port", type=int, default=47900)
    parser.add_argument("--rooms", type=int, default=200, help="最多同时登记多少个房间")
    parser.add_argument("--guests", type=int, default=32, help="一个房间最多中转多少人")
    parser.add_argument("--per-address", type=int, default=48, help="一个地址最多多少条连接")
    parser.add_argument("--room-kbps", type=int, default=0, help="一个房间每秒最多多少 KB，0 为不限")
    parser.add_argument("--total-kbps", type=int, default=0, help="全部加起来每秒最多多少 KB，0 为不限")
    options = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
    relay = Relay(options.rooms, options.guests, options.per_address, options.room_kbps * 1024, options.total_kbps * 1024)
    server = await asyncio.start_server(relay.serve, options.host, options.port, limit=CHUNK * 2)
    log.info("listening on %d", options.port)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
