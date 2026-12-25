# Audastra 联机服务器

几台电脑一起改一张地图时，数据在编辑器之间直接传。两边都在路由器后面时，要有一台有公网地址的电脑帮他们找到对方，这个程序就是做这件事的。

程序只有一个文件 `audastra_relay.py`，只用 Python 自带的库，Linux 和 Windows 都能跑。试过的最低版本：Linux 上 Python 3.10，Windows 上 3.11.4。

## 两种用法

| | 只握手 | 握手加中转 |
|---|---|---|
| 命令 | `python3 audastra_relay.py --handshake-only` | `python3 audastra_relay.py --room-kbps 512 --total-kbps 4096` |
| 做什么 | 告诉两边对方在哪，让他们自己直连 | 同左；直连不了的，内容也由它转发 |
| 占多少带宽 | 每个房间每分钟几个小包；一个房间最多每秒 64 KB，全部加起来最多 512 KB | 看改动多少；新加入的人没有同一张地图时要把整张图传过去 |
| 要放行的端口 | UDP 47900 | UDP 和 TCP 47900 |
| 连不上的情况 | 两边的路由器都管得严时直连不了，那样的两台电脑经它连不上 | 都能连 |

带宽小的服务器用“只握手”就行，大多数家用网络能直连。

## 在 Linux 上开机自动运行

```sh
sudo mkdir -p /opt/audastra-room
sudo cp audastra_relay.py /opt/audastra-room/
sudo cp audastra-room.service /etc/systemd/system/
sudo systemctl enable --now audastra-room
systemctl status audastra-room
```

`audastra-room.service` 默认是“只握手”，用一个临时的普通账号运行，写不了磁盘。要连中转一起做，把里面的 `--handshake-only` 换成 `--room-kbps 512 --total-kbps 4096`，再执行 `sudo systemctl daemon-reload` 和 `sudo systemctl restart audastra-room`。

防火墙和云服务器的安全组都要放行上表里的端口。

停用：`sudo systemctl disable --now audastra-room`，再删掉上面两个文件。

## 在 Windows 上运行

双击 `start-handshake.bat`（只握手）或 `start-relay.bat`（握手加中转）。文件夹里带着 `python` 的直接能用（要 Windows 10 或 Server 2016 以上），没带的要先装 Python 3.11 以上。

第一次运行时 Windows 会问是否允许访问网络，选允许。窗口关掉就停了。要换端口或限速，用记事本打开那个文件，改 `audastra_relay.py` 后面的选项。

## 在编辑器里用自己的服务器

点标题栏右边的“联机”，开房间前把服务器选成“自己的服务器”，填 `地址` 或 `地址:端口`，不写端口就是 47900。邀请里带着这个地址，加入的人不用填。

自己编译 Audastra 时，用 CMake 变量 `ROOM_SERVER`（`地址` 或 `地址:端口`）设定默认的服务器；不设就没有默认的。

## 选项

| 选项 | 默认 | 含义 |
|---|---|---|
| `--handshake-only` | 关 | 只握手，不转发内容，不开 TCP |
| `--host` | 全部地址 | 监听的地址 |
| `--port` | 47900 | 端口 |
| `--rooms` | 200；只握手时 5000 | 最多同时登记多少个房间 |
| `--rooms-per-address` | 32 | 一个地址最多登记多少个房间 |
| `--guests` | 32 | 一个房间最多带多少人 |
| `--per-address` | 48 | 一个地址最多多少条 TCP 连接 |
| `--room-kbps` | 不限；只握手时 64 | 一个房间每秒最多转发多少 KB，0 为不限 |
| `--total-kbps` | 不限；只握手时 512 | 全部加起来每秒最多转发多少 KB，0 为不限 |

Windows 上最多同时收 400 条 TCP 连接，再多的会被告知人满。

## 它看得到什么

内容由编辑器在两端加密，服务器没有钥匙。它看得到房间号的摘要、两边的网络地址和流量大小，只放在内存里用来带话和限制数量，不写磁盘。日志里每小时记一次数量：几个房间、握手多少次、转发多少字节；不记地址。

## 检查程序

```sh
python3 test_audastra_relay.py
```

在本机开临时端口，把登记、敲门、换房主、限速和各种坏数据都走一遍，不到一分钟。
