#!/usr/bin/env python3
"""Audastra 联机服务器：帮没有公网地址的两台电脑找到对方。有两种用法：

  只握手      python3 audastra_relay.py --handshake-only
              告诉两边对方在哪，让他们自己直连，带完几个小包就没它的事了。几乎不占带宽，只用 UDP。
              有些路由器不让直连，那样的两台电脑经它连不上。
  握手加中转  python3 audastra_relay.py --room-kbps 512 --total-kbps 4096
              直连不了的，内容也由它转发。要占带宽，UDP 和 TCP 都用。

端口默认是 47900。放到公网上时用普通账号运行。只用 Python 自带的库，试过的最低版本：Linux 3.10，Windows 3.11.4。
内容从头到尾由编辑器自己加密，这里看不到。看得到的是房间号的摘要、两边的网络地址和流量大小，只在内存里用来
带话和限制数量，不写磁盘也不写进日志。

TCP 的约定（见 src/QtCollab/RoomRelay.h）：
  连上以后先发 46 字节：b"AUDR"、版本 1、种类、16 字节 key、16 字节 owner、8 字节次序（低位在前）。
  种类 1（房主登记）：key 是房间摘要，owner 是这个房间的房主才知道的随机数，次序是第几个接手的。答 b"R"；
      有人来时发 b"G" + 16 字节凭据；每 20 秒发 b"P"，对方答 b"P"。断开后给同一个 owner 留两分钟。
      房主换了人，后接手的次序大，来了就把原来那个顶掉；原来的再来登记，答 b"T"。
  种类 2（来宾）：key 是房间摘要。房主来接以后答 b"O"，从这里开始是两边的数据；没有这个房间答 b"N"。
  种类 3（房主来接）：key 是凭据。接通后同样答 b"O"。
  人满或太频繁答 b"F"。

UDP 用同一个端口（见 src/Collab/PacketHub.cpp），每个包的第一个字节是种类：
  B0 房主登记：16 字节房间摘要、16 字节 owner、8 字节次序、8 字节回执。答 B1：1 字节结果、8 字节回执、房主的地址。
     结果 1 是登记上了；4 也是，但这里只握手；0 是回执不对，带上答回来的这个再来一次；2 是满了；3 是已经有后接手的。
     这样登记的人必须真的在那个地址上。每 15 秒来一次，45 秒没来就当作他走了。
  B2 来宾敲门：房间摘要、他自己取的 16 字节编号、招呼。转给房主：B3、编号、来宾的地址、招呼。没有这个房间时答 B6、编号。
  B4 传话：编号、内容。来宾发的原样给房主，房主发的原样给来宾，别人发的不理。
     只握手时，只有房主对招呼的回答会给来宾，写成 B5、编号、回答；来宾敲一次门最多给他 4 个。其余的都不传。
  地址是 16 字节 IP（IPv4 写成 ::ffff:a.b.c.d）和 2 字节端口（低位在前），全部和 FF 异或，免得路由器改掉它。
"""
import argparse
import asyncio
import collections
import hashlib
import hmac
import ipaddress
import logging
import secrets
import socket
import struct
import sys
import time

HELLO = 46
MAGIC = b"AUDR\x01"
READY, KNOCK, PING, OPEN, NONE, FULL, TAKEN = b"R", b"G", b"P", b"O", b"N", b"F", b"T"
HELLO_SECONDS, WAIT_SECONDS, PING_SECONDS, QUIET_SECONDS, KEEP_SECONDS = 5, 10, 20, 60, 120
CHUNK = 64 * 1024
REGISTER, SEEN, KNOCK_AT, VISITOR, CARRY, REPLY, NO_ROOM = 0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6
LARGEST_PACKET, LARGEST_KNOCK = 1500, 512
HELLO_AT, ANSWER, GREETING = 0xA1, 0xA2, 297  # 编辑器的招呼和回答：第一个字节，一共多长
KNOCKS_PER_SECOND, ANSWERS_PER_KNOCK = 8, 4
HERE_SECONDS, SETTLED_SECONDS = 45, 2  # 房主多久没登记就当作走了；他换一块网卡说话，多久以后才跟着换
WINDOWS = sys.platform == "win32"
MOST_CONNECTIONS = 400 if WINDOWS else 0  # TCP 连接一共多少条，0 为不限；见 run：Windows 上一次最多看 512 个套接字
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

    def allow(self, count):
        """UDP 用：不够就丢掉，两边自己会慢下来。"""
        if not self.per_second:
            return True
        now = time.monotonic()
        self.saved = min(self.per_second * 2.0, self.saved + (now - self.at) * self.per_second)
        self.at = now
        if self.saved < count:
            return False
        self.saved -= count
        return True


class Room:
    def __init__(self, owner, per_second, home=None):
        self.owner = owner
        self.home = home  # 从哪里登记来的，见 Relay.home
        self.rank = 0
        self.writer = None
        self.gone_at = None
        self.pairs = 0
        self.rate = Rate(per_second)
        self.hosts = {}  # UDP：房主登记过的地址 -> 最近一次的时间；他有几块网卡就可能有几个
        self.guests = {}  # UDP：编号 -> Guest

    def here(self, now):
        for spot in [spot for spot, at in self.hosts.items() if now - at > HERE_SECONDS]:
            del self.hosts[spot]
        return self.hosts


class Guest:
    def __init__(self, spot):
        self.spot = spot  # 来宾在哪；spot 是 (收发用的那一头, 地址)
        self.host = None  # 房主正用哪个地址和他说话
        self.host_at = 0.0
        self.at = 0.0
        self.knocks = Rate(KNOCKS_PER_SECOND)
        self.answers = 0  # 只握手时，还能给他几个回答


class Relay:
    def __init__(self, rooms=200, guests=32, per_address=48, room_rate=0, total_rate=0, carries=True, rooms_per_address=32):
        self.limits = (rooms, guests, per_address)
        self.rooms_per_address = rooms_per_address
        self.homes = collections.Counter()
        self.carries = carries  # 为 False 时只握手
        self.knocks = 0
        self.swept = 0.0
        self.room_rate = room_rate
        self.total = Rate(total_rate)
        self.rooms = {}
        self.tokens = {}  # UDP：来宾的编号 -> 房间
        self.secret = secrets.token_bytes(32)
        self.waiting = {}
        self.addresses = collections.Counter()
        self.bytes = 0

    async def serve(self, reader, writer):
        address = (writer.get_extra_info("peername") or ("?",))[0]
        self.addresses[address] += 1
        try:
            if self.addresses[address] > self.limits[2] or 0 < MOST_CONNECTIONS < sum(self.addresses.values()):
                await self._say(writer, FULL)
                return
            hello = await asyncio.wait_for(reader.readexactly(len(MAGIC)), HELLO_SECONDS)
            if hello != MAGIC:
                return
            hello += await asyncio.wait_for(reader.readexactly(HELLO - len(MAGIC)), HELLO_SECONDS)
            kind, key, owner = hello[5], hello[6:22], hello[22:38]
            if kind == 1:
                await self._host(reader, writer, key, owner, int.from_bytes(hello[38:], "little"), address)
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
        if now - self.swept < 1:
            return
        self.swept = now
        for key, room in list(self.rooms.items()):
            if room.writer or room.here(now):
                room.gone_at = None
            elif room.gone_at is None:
                room.gone_at = now
            elif now - room.gone_at > KEEP_SECONDS:
                for token in room.guests:
                    self.tokens.pop(token, None)
                self.homes[room.home] -= 1
                if not self.homes[room.home]:
                    del self.homes[room.home]
                del self.rooms[key]

    @staticmethod
    def home(address):
        """数一个地方登记了几个房间用：IPv4 按地址，IPv6 按 /64。"""
        try:
            ip = ipaddress.ip_address(address.split("%")[0])
        except ValueError:
            return address
        return ip if ip.version == 4 else ipaddress.ip_network((ip, 64), strict=False)

    def _room(self, key, owner, rank, address):
        """登记房间，返回房间和答话。登记不上时房间为 None。"""
        self._forget_old_rooms()
        room = self.rooms.get(key)
        if room is None:
            home = self.home(address)
            if len(self.rooms) >= self.limits[0] or self.homes[home] >= self.rooms_per_address:
                return None, FULL
            room = self.rooms[key] = Room(owner, self.room_rate, home)
            self.homes[home] += 1
        elif not secrets.compare_digest(room.owner, owner):
            return None, FULL
        if rank < room.rank and (room.writer or room.here(time.monotonic())):
            return None, TAKEN
        if rank != room.rank:  # 换了房主
            room.rank = rank
            room.hosts.clear()
            if room.writer:
                room.writer.close()
                room.writer = None
        return room, READY

    async def _host(self, reader, writer, key, owner, rank, address):
        room, word = self._room(key, owner, rank, address)
        if room is None:
            await self._say(writer, word)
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
                if not done.done():  # 整个服务停下来时，对面那条可能已经先取消了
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


class Packets(asyncio.DatagramProtocol):
    """UDP 的那一半。IPv4 和 IPv6 各开一个，共用同一个 Relay。"""

    def __init__(self, relay):
        self.relay = relay
        self.transport = None
        self.secret = relay.secret

    def connection_made(self, transport):
        self.transport = transport
        sock = transport.get_extra_info("socket")
        for option in (socket.SO_RCVBUF, socket.SO_SNDBUF):
            sock.setsockopt(socket.SOL_SOCKET, option, 4 * 1024 * 1024)

    def error_received(self, error):
        pass  # 对方那边没有程序在听

    def datagram_received(self, data, address):
        if not 17 < len(data) <= LARGEST_PACKET:
            return
        spot = (self, address)
        if data[0] == CARRY:
            self._carry(data, spot)
        elif data[0] == KNOCK_AT and 33 < len(data) <= LARGEST_KNOCK:
            self._knock(data, spot)
        elif data[0] == REGISTER and len(data) == 49:
            self._register(data, spot)

    @staticmethod
    def _place(address):
        ip = ipaddress.ip_address(address[0].split("%")[0])
        packed = ip.packed if ip.version == 6 else b"\0" * 10 + b"\xff\xff" + ip.packed
        return bytes(byte ^ 0xFF for byte in packed + struct.pack("<H", address[1]))

    def _register(self, data, spot):
        key, owner, rank, cookie = data[1:17], data[17:33], int.from_bytes(data[33:41], "little"), data[41:49]
        place = self._place(spot[1])
        right = hmac.new(self.secret, place, hashlib.sha256).digest()[:8]
        result = 0
        if hmac.compare_digest(cookie, right):
            room, word = self.relay._room(key, owner, rank, spot[1][0])
            result = {READY: 1 if self.relay.carries else 4, FULL: 2, TAKEN: 3}[word]
            if room:
                room.hosts.pop(spot, None)
                room.hosts[spot] = time.monotonic()  # 最近登记的排在最后
                while len(room.hosts) > 4:
                    del room.hosts[next(iter(room.hosts))]
        self.transport.sendto(bytes((SEEN, result)) + right + place, spot[1])

    def _knock(self, data, spot):
        key, token = data[1:17], data[17:33]
        if not self.relay.carries and (len(data) != 33 + GREETING or data[33] != HELLO_AT):
            return
        room, now = self.relay.rooms.get(key), time.monotonic()
        if room is None or not (room.here(now) or room.writer):
            self.transport.sendto(bytes((NO_ROOM,)) + token, spot[1])
            return
        if self.relay.tokens.get(token, room) is not room:
            return
        guest = room.guests.get(token)
        if guest is None:
            for old in [old for old, one in room.guests.items() if now - one.at > QUIET_SECONDS]:
                self._forget(room, old)
            if len(room.guests) >= self.relay.limits[1]:
                self._forget(room, min(room.guests, key=lambda old: room.guests[old].at))
            guest = room.guests[token] = Guest(spot)
            self.relay.tokens[token] = room
        if not guest.knocks.allow(1):
            return
        self.relay.knocks += 1
        guest.answers = ANSWERS_PER_KNOCK
        guest.spot, guest.at = spot, now
        packet = bytes((VISITOR,)) + token + self._place(spot[1]) + data[33:]
        for host in room.hosts:
            self._pass(room, packet, host)

    def _forget(self, room, token):
        del room.guests[token]
        self.relay.tokens.pop(token, None)

    def _carry(self, data, spot):
        token, now = data[1:17], time.monotonic()
        room = self.relay.tokens.get(token)
        if room is None:
            return
        guest = room.guests[token]
        if not self.relay.carries:
            if spot in room.hosts and len(data) == 17 + GREETING and data[17] == ANSWER and guest.answers:
                guest.answers -= 1
                self._pass(room, bytes((REPLY,)) + data[1:], guest.spot)
            return
        if spot == guest.spot:
            guest.at = now
            host = guest.host if guest.host in room.hosts else next(reversed(list(room.hosts)), None)
            if host:
                self._pass(room, data, host)
        elif spot in room.hosts:
            if guest.host not in room.hosts or guest.host == spot or now - guest.host_at > SETTLED_SECONDS:
                guest.host, guest.host_at = spot, now
            self._pass(room, data, guest.spot)

    def _pass(self, room, packet, spot):
        self.relay.bytes += len(packet)
        if room.rate.allow(len(packet)) and self.relay.total.allow(len(packet)):
            spot[0].transport.sendto(packet, spot[1])


async def open_packets(relay, host, port):
    """在给定的地址上听 UDP；host 为空时 IPv4 和 IPv6 都听。"""
    places = [host] if host else ["0.0.0.0", "::"]
    opened = []
    for place in places:
        family = socket.AF_INET6 if ":" in place else socket.AF_INET
        try:
            sock = socket.socket(family, socket.SOCK_DGRAM)
            if family == socket.AF_INET6:
                sock.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
            sock.setblocking(False)
            sock.bind((place, port))
        except OSError as error:
            log.warning("no UDP on %s: %s", place, error.strerror)
            continue
        transport, _ = await asyncio.get_running_loop().create_datagram_endpoint(lambda: Packets(relay), sock=sock)
        opened.append(transport)
    return opened


def read_options(arguments=None):
    parser = argparse.ArgumentParser(description="Audastra 联机服务器")
    parser.add_argument("--handshake-only", action="store_true", help="只帮两边找到对方，不转发内容；只用 UDP")
    parser.add_argument("--host", default=None, help="监听的地址，默认全部")
    parser.add_argument("--port", type=int, default=47900)
    parser.add_argument("--rooms", type=int, default=0, help="最多同时登记多少个房间，默认 200，只握手时 5000")
    parser.add_argument("--rooms-per-address", type=int, default=32, help="一个地址最多登记多少个房间")
    parser.add_argument("--guests", type=int, default=32, help="一个房间最多带多少人")
    parser.add_argument("--per-address", type=int, default=48, help="一个地址最多多少条 TCP 连接")
    parser.add_argument("--room-kbps", type=int, default=None, help="一个房间每秒最多多少 KB，0 为不限；默认不限，只握手时 64")
    parser.add_argument("--total-kbps", type=int, default=None, help="全部加起来每秒最多多少 KB，0 为不限；默认不限，只握手时 512")
    options = parser.parse_args(arguments)
    # 知道房间号的人可以一直换编号来敲门，每个房间总共能带多少话也要有个数。
    usual = (5000, 64, 512) if options.handshake_only else (200, 0, 0)
    options.rooms = options.rooms or usual[0]
    options.room_kbps = usual[1] if options.room_kbps is None else options.room_kbps
    options.total_kbps = usual[2] if options.total_kbps is None else options.total_kbps
    return options


async def main(options):
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
    carries = not options.handshake_only
    relay = Relay(options.rooms, options.guests, options.per_address, options.room_kbps * 1024, options.total_kbps * 1024,
                  carries, options.rooms_per_address)
    server = await asyncio.start_server(relay.serve, options.host, options.port, limit=CHUNK * 2, backlog=16 if WINDOWS else 100) if carries else None
    packets = await open_packets(relay, options.host, options.port)
    if not packets and not server:
        raise SystemExit("no address to listen on")
    log.info("%s on %d, UDP %s", "handshake and relay" if carries else "handshake only", options.port, "on" if packets else "off")
    said = None
    while True:  # 每小时记一次数量，没有变化就不记
        for _ in range(3600):
            await asyncio.sleep(1)  # Windows 上要醒来才听得见 Ctrl+C
        now = (len(relay.rooms), relay.knocks, relay.bytes)
        if now != said:
            log.info("rooms %d, handshakes so far %d, bytes so far %d", *now)
        said = now


def run(arguments=None):
    options = read_options(arguments)
    if not WINDOWS:
        asyncio.run(main(options))
        return
    # Windows 默认的那种事件循环在有的版本（例如 3.11.4）里，只要有一个房主的端口没人听了，就再也收不到 UDP。
    loop = asyncio.SelectorEventLoop()
    try:
        loop.run_until_complete(main(options))
    finally:
        tasks = asyncio.all_tasks(loop)
        for task in tasks:
            task.cancel()
        if tasks:
            loop.run_until_complete(asyncio.gather(*tasks, return_exceptions=True))
        loop.close()


if __name__ == "__main__":
    try:
        run()
    except KeyboardInterrupt:
        pass
