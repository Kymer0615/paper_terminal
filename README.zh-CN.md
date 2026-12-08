# PaperTerminal

[English](README.md) | 简体中文

在 [M5Stack PaperS3](https://docs.m5stack.com/en/core/PaperS3)（ESP32-S3，4.7 寸 960×540 墨水触摸屏）上运行的**独立 SSH 终端**：WiFi + libssh + libvterm，直接画在墨水屏上，不需要电脑或树莓派。

![本地控制台和触摸键盘](docs/images/console.png)

```
pt> ssh myserver
user@myserver:~$ yazi            ← Sixel 预览图片 / PDF
user@myserver:~$ exit
[connection closed]
pt> view                         ← 书架界面：点一本就开始读
```

![阅读器](docs/images/reader.png)

## 目录

- [功能](#功能)
- [硬件](#硬件)
- [安装](#安装)
- [快速上手](#快速上手)
- [命令参考](#命令参考)
  - [Cloudflare Tunnel](#cloudflare-tunnel)
  - [企业 WiFi（eduroam）](#企业-wifieduroam)
  - [多个网络](#多个网络)
- [触摸键盘](#触摸键盘)
- [屏幕旋转和字号](#屏幕旋转和字号)
- [图片（Sixel）和 yazi](#图片sixel和-yazi)
- [剪贴板（OSC 52）](#剪贴板osc-52)
- [阅读器（view）](#阅读器view)
- [浏览器（web）](#浏览器web)
- [文件、scp、命令历史](#文件scp命令历史)
- [电源键、关机和封面](#电源键关机和封面)
- [番茄钟](#番茄钟)
- [锁](#锁)
- [从源码编译](#从源码编译)
- [已知限制和排错](#已知限制和排错)
- [开发者工具](#开发者工具)
- [许可证](#许可证)

## 功能

- **SSH**：设备自己的 ed25519 密钥；保存主机，可以经跳板机（ProxyJump）或 Cloudflare Tunnel（不需要 cloudflared）连接；首次连接确认主机密钥，之后密钥变了就拒绝连接。SSH 收发在单独的任务里，网络慢、经跳板机时界面也不卡。
- **终端**：libvterm 实现的 xterm-256color：备用屏幕、鼠标上报、括号粘贴、改变大小时重排、256 行本地回滚。
- **墨水屏**：每次变化立刻用 1-bit 快速刷新（打字约 30 ms 出字），静止约 1.2 s 后有灰色或快速刷新累积多的区域用 16 级灰重刷一次。
- **字体**：每格 12×24 像素（横屏 80×22），可换 8×16、10×20、14×28、16×32；框线、方块、Powerline、盲文由程序绘制，相邻格子严丝合缝；中文用 M5GFX 的 efont。
- **触摸键盘**：三页（字母、数字符号、功能键），Shift/Ctrl/Alt 可单次、锁定或按住组合；在终端区滑动滚屏，长按拖动选择文字。
- **自动横竖屏**（IMU），可锁定。
- **Sixel 图片**：yazi、chafa、img2sixel、timg 等。
- **剪贴板**：触摸选择复制、远端 OSC 52、Paste 键、`clip` 命令。
- **番茄钟**：后台计时，显示在状态栏，阶段切换时蜂鸣；还有全屏计时页面。
- **锁**：开机和锁屏时要输入 PIN 或密码，连续输错会被锁定一段时间。
- full 版另有：**阅读器**（txt/md/epub/cbz/图片，PDF 由 SSH 主机渲染）、**文字浏览器**、`ping`/`nslookup`/`scp`/`wget`、microSD 卡**文件命令**、存在卡上的**命令历史**、自定义**关机封面**。

## 硬件

- 一台 **M5Stack PaperS3** 就够了（ESP32-S3R8，16 MB flash，8 MB PSRAM，4.7 寸 960×540 墨水触摸屏，自带电池、IMU、蜂鸣器）。
- **microSD 卡**（FAT32）可选：阅读器、文件命令、scp/wget 下载、命令历史保存要用。没有卡时这些功能提示“no microSD card”，其余照常。
- 一根 USB-C 线，用于刷机和充电。

## 安装

有三种方式，选一种即可。固件有两个版本：

| 版本 | 内容 | 大小（app） |
|---|---|---|
| `full`（推荐） | 全部功能，5 种字号；阅读器支持 emoji（数据 0.86 MB，放在单独的分区） | 约 5.8 MB |
| `lite` | SSH 终端 + 触摸键盘 + Sixel + 剪贴板 + 命令历史（仅内存），12×24 / 16×32 两种字号 | 约 4.4 MB |

1. **网页刷机**：用桌面版 Chrome 或 Edge 打开 <https://kymer0615.github.io/paper_terminal/>，USB-C 连接 PaperS3，点“安装”。它把 bootloader、分区表和程序分开写入，所以升级时（不勾选 erase）设置会保留。说明见 [`docs/README.md`](docs/README.md)（英文）。
2. **下载镜像自己刷**：从 [Releases](https://github.com/Kymer0615/paper_terminal/releases) 下载，先 `pip install esptool`：
   * 首次安装：`paper_terminal-full.bin`（或 `-lite`），合并好的单个镜像，从地址 0 开始写。它会覆盖保存设置的区域，**升级时不要用它**：
     ```sh
     esptool.py --chip esp32s3 write_flash 0x0 paper_terminal-full.bin
     ```
   * 升级：`paper_terminal-full-app.bin`，只有程序本身，写到 0x10000（设置保留）；`full` 再加上 emoji 数据 `paper_terminal-emoji.bin`，写到 0x650000：
     ```sh
     esptool.py --chip esp32s3 write_flash 0x10000 paper_terminal-full-app.bin 0x650000 paper_terminal-emoji.bin
     ```
     emoji 数据要放在 `emoji` 分区里，这个分区是随新分区表加入的（见[更新日志](CHANGELOG.md)）。在那之前装的设备，用网页刷机装一次（设置保留）或者写一次单个镜像，就有了新分区表；在那之前只写程序镜像也能正常用，只是 emoji 显示成方框。`status` 会显示 emoji 数据在不在。
   也可以用 M5Burner（如果已经上架，见 [`docs/M5BURNER.md`](docs/M5BURNER.md)，英文）。它写的是单个镜像，每次都会清掉设置：首次安装可以用它，升级请用网页刷机或上面的程序镜像。
3. **从源码编译**：见[从源码编译](#从源码编译)，`pio run -e full -t upload`。

**第一次刷机**（机器里还是出厂固件）时工具可能没法自动复位：USB 连着电脑，长按电源键直到背面的灯闪红色，再开始刷。

**刷完以后**芯片常常还停在 ROM 下载模式，屏幕没有变化：**长按电源键关机，拔掉 USB 再插上，短按电源键开机**。之后再刷一般不用按键。

升级时不要擦除整个 flash（`erase_flash` 或网页安装器里的“erase”），否则 WiFi、密钥、主机列表、书签和封面都会被清掉。单个镜像（从 0x0 写的 `paper_terminal-*.bin`、M5Burner）会清掉存在 NVS 里的设置（WiFi、设备密钥、主机、已知主机密钥、锁和其他设置），封面和书签不受影响。

## 快速上手

开机后是本地控制台 `pt>`。触摸键盘自动出现在屏幕下方；也可以用电脑键盘通过 USB 输入（`python3 host/ptkeys.py`）。

```sh
pt> wifi "MyNetwork"                 # 会提示输入密码（不显示），设置掉电不丢
pt> keygen                           # 生成设备的 ed25519 密钥（只需一次）
pt> pubkey                           # 显示公钥：屏幕上有文字和二维码，USB 串口也会打印
```

把 `pubkey` 显示的那一行加进服务器的 `~/.ssh/authorized_keys`，然后：

```sh
pt> host add myserver user@example.com          # 端口不是 22 时写 user@example.com:2222
pt> host add jump user@gateway.example.com
pt> host add lab user@10.0.0.5 via jump         # 经跳板机 jump 连接
pt> ssh myserver                                # 第一次会问是否信任主机密钥，输入 yes
user@myserver:~$ ...
```

SSH 会话里先回车，再输入 `~.` 断开（和 OpenSSH 一样；`~~` 发送一个 `~`）。私钥只保存在设备的 NVS 里。

## 命令参考

`help` 只列出当前固件里编进去的命令；Tab 补全同样如此。

```
wifi "<ssid>"                      save and join a network (asks for the password, not shown);
                                   for a saved one Enter keeps its settings: switch to it now
wifi -e "<ssid>" [pap]             join a WPA2-Enterprise network such as eduroam (asks for the login)
wifi                               show the state and the saved networks
wifi -d "<ssid>"                   forget a saved network
scan                               list networks
keygen [-f]                        create the device ed25519 key (-f replaces it)
pubkey                             show the public key (screen + QR code + USB serial)
hosts                              saved hosts
host add <name> <user@host[:port]> [via <name> | via cloudflare]   host rm <name>
host token <name> [clear]          Cloudflare Access service token for a via cloudflare host
ssh <name> | ssh <user@host[:port]> [via <name> | via cloudflare]   (~. disconnects)
known                              trusted host keys
forget <host:port>                 forget a host key (after the server's key really changed)
font [8|10|12|14|16|+|-]           terminal font size (cell width in px; lite: 12|16)
rotate [auto|lock|0|90|180|270]    screen rotation (auto = follow the IMU); shows the IMU reading
standby [now | off | <minutes>]   sleep after that long without input (default 10); a touch wakes it
bell [on|off]                      beep on the terminal bell (^G), default on
epd [4..40]                        e-ink frame period in ms (default 15): longer = cleaner, shorter = faster
history [n | -c]                   past commands (Up/Down: by prefix, Ctrl-R: search, !! !n !-n !abc)
tz [城市 | detect | utc]           时区（交互式搜索，见下）
date                               当前日期和时间
statusbar [on|off]                 顶部状态栏：时间、SSH 主机、WiFi、电量
pomo [start | pause | resume | skip | stop | status | set]   番茄钟，显示在状态栏；只输入 pomo 打开计时器界面
lock [on | off | now | passcode | clear]   用 PIN 或密码锁屏（见“锁”）
poweroff | shutdown | off          power off (shows the cover; on USB power: standby)
status                             battery, WiFi, memory, last boot, font, rotation, device key
clear | refresh | reboot           clear the screen / flashing clean redraw / restart

full build:
view [<file> | <dir>/ | <name>:<path> | <n>]   reader: txt/md/epub/cbz/pictures (SD or host), pdf (host); plain view: the books screen
web [<address> | <search words>]      text web browser (plain web: last page)
ping <host> [n] | nslookup <name>     network checks (Ctrl-C stops; saved host names work)
scp [-r] <host>:<path> [sd path]      download to the microSD card (default: current directory)
scp [-r] <sd path> <host>:[path]      upload from the card
scp <host1>:<path> <host2>:[path]     copy between hosts through the device's memory (a few MB)
wget <url> [sd path]                  download to the microSD card (https without certificate checks)
cd pwd ls cat cp mv rm mkdir df       files on the microSD card
clip [text | clear]                   show / set / clear the clipboard
cover [<picture> | <host>:<picture> | off]   power-off cover picture (JPEG/PNG/WebP); plain cover: preview
cover lock [<picture> | <host>:<picture> | off]   锁开着时关机改用的封面
```

命令行编辑：←/→、Home/End、Ctrl-A/E/B/F/K/U/W、Ctrl-L 清屏；Tab 补全命令，再按命令补全它自己的参数：子命令（`rotate`、`pomo`、`lock` 等）、`wifi` 的已存网络、`ssh`/`host` 的主机、`view` 最近读过的书、`scp` 的 `主机:` 和卡上路径、文件命令的卡上路径，其余命令补全以前在同一位置输入过的内容（来自历史）；候选多时再按 Tab 出菜单。参数里有空格时用引号或反斜杠（`wifi "My Network"`）；引号只在词首才起作用，`it's` 这样的撇号会原样保留。

### Cloudflare Tunnel

通过 [Cloudflare Tunnel](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/) 发布的服务器（电脑上用 `ProxyCommand cloudflared access ssh --hostname %h` 连接的那种），设备可以直接连，不需要 cloudflared：设备向 `https://<hostname>` 建立 WebSocket，在里面跑 SSH，和 cloudflared 用的是同一个协议。

```sh
pt> host add home user@ssh.example.com via cloudflare
pt> ssh home
```

- 端口不起作用（SSH 最终连到哪里由隧道的 ingress 规则决定），只用来记录保存的主机密钥。
- 不校验 https 证书（设备上没有 CA 证书库）。SSH 自己的主机密钥校验（首次确认）照样能发现中间人。
- 如果这个域名开了 **Cloudflare Access**，设备做不了浏览器登录：在 Cloudflare Zero Trust 里建一个 service token，在应用的策略里允许它（动作选 *Service Auth*），再用 `host token home` 保存（会问 client ID 和 secret，secret 不显示）。`host token home clear` 删除。没开 Access 就不需要 token。
- `scp`、`view 主机:路径` 和 `cover auto` 用法一样。隧道后面的主机可以当其他主机的跳板机，比如只有它能访问的内网机器（ZeroTier、Tailscale、局域网）：`host add desk user@10.147.17.5 via myserver`。经 cloudflare 连接的主机自己不能再设跳板机。
- 不开 Access 时，任何知道域名的人都能连到你的 sshd：只允许密钥登录（`PasswordAuthentication no`）。sshd 看到的所有连接都来自本机的 cloudflared，所以 fail2ban 这类按 IP 封禁的工具在这里没用。

### 企业 WiFi（eduroam）

WPA2-Enterprise 网络（802.1X，用户名加密码登录，例如 eduroam）用 `wifi -e` 连接。`scan` 会在这类网络后面标 `(enterprise: wifi -e)`。

```sh
pt> wifi -e eduroam
username (often the full address, user@example.edu): user@example.edu
password (not shown):
outer identity, e.g. anonymous@example.edu (Enter: the username): anonymous@example.edu
CA certificate: a .pem/.crt/.cer file on the microSD card, or paste the PEM text
and an empty line (Enter: none): /eduroam-ca.pem
joining eduroam ... (q: stop waiting)
connected, 10.12.34.56
```

- **认证方式**：默认支持 PEAP，以及内层为 MSCHAPv2 的 EAP-TTLS（用哪个由服务器决定）。内层是 PAP 的 TTLS 要加 `pap`：`wifi -e eduroam pap`。不支持只用证书登录的 EAP-TLS。
- **CA 证书**：学校或机构的 eduroam / IT 说明页会写明（或提供下载）给 RADIUS 服务器签名的 CA。把它放到 microSD 卡上（PEM 或 DER 都行）并输入路径，或者直接粘贴 PEM 文本（`-----BEGIN CERTIFICATE-----` ……）再加一个空行，比如通过 USB 串口粘贴。证书会和设置一起保存，之后不再需要卡。无法解析的证书（不完整、损坏）会被拒绝。不给 CA 时不会校验服务器，同名的假热点可能骗到密码，命令会给出警告。只校验证书是否由这个 CA 签发，不校验证书里的服务器名（框架自带的 supplicant 做不到），所以机构自建的私有 CA 比公共 CA 更安全。
- **外层身份**：在 TLS 隧道建立之前以明文发送。很多机构建议填 `anonymous@<realm>`；直接回车就用用户名。
- `wifi` 显示保存的登录信息（不显示密码）、是否校验服务器，没连上时还显示最近的错误。它和其他网络一起保存（见下一节）。
- 只能连 2.4 GHz 的接入点。

### 多个网络

用 `wifi` 或 `wifi -e` 连过的网络都会保存（最多 20 个），按最近连上的顺序排。开机先连最近用过的那个；它不在范围内（或 10 秒内没连上）时，扫描一次，连信号最强的已保存网络；一个都不在时每分钟再找一次。`wifi` 列出全部（`*` 是当前连着的）；`wifi "<ssid>"` 后在密码提示处直接回车，就立即切到这个已保存的网络；`wifi -d "<ssid>"` 删除一个。

### 时区

设一次，时钟（阅读器状态栏、`date`）就显示本地时间，夏令时自动切换。时间本身在 WiFi 连上后通过 NTP 校准。

```
tz                 显示当前时区和时间，然后提示输入：城市、国家或时区名
                   （london、上海、tokyo、new york、Europe/Berlin ……）、detect，或直接回车保持不变
tz <城市>          直接搜索；只有一个匹配就直接设置，多个匹配会列出编号让你选
tz detect          按这个网络的公网 IP 查询时区（设置前先问你确认）
tz utc             恢复 UTC
tz <POSIX 规则>    直接设规则，例如 tz CET-1CEST,M3.5.0,M10.5.0/3
date               当前日期、时间和时区
```

- 内置约 80 个时区，覆盖各大洲，城市名支持中文和英文。列表里没有的城市：搜附近的大城市或国家名，或者直接输入 POSIX 规则。
- `detect` 会把设备的公网 IP 发给 ip-api.com，只有你主动输入时才会用；需要编译时打开 `PT_NETTOOLS` 或 `PT_WEB`。

## 触摸键盘

- 没有硬件键盘时一直显示在屏幕下方（横屏占 220 像素，竖屏 264），终端缩到键盘上面那几行，正在输入的那一行始终看得见；SSH 会话会收到新的窗口大小。
- 三页：字母页、数字符号页（`123`）、功能页（`Fn`：F1–F12、Ins/Del/Home/End/PgUp/PgDn、`< > ?`、^C ^D ^Z、锁屏 Lock、字号 A-/A+、旋转锁 Rot、整屏刷新 Rfsh、Paste）。底行固定是 Ctrl、Alt、换页键、空格、方向键和收起键。
- Shift / Ctrl / Alt：点一下只作用于下一个键；**长按**（0.5 s）或双击锁定，再点一下解锁；也可以一根手指按住它、另一根手指点别的键。激活时键反白，锁定时下面多一条白杠。
- 普通键按住 0.45 s 后自动连发。
- 右下角的键收起键盘，终端恢复整屏；轻点屏幕任意位置再弹出来。
- 在终端区**上下滑动 = 滚动**（手指往下 = 看更早的内容）：
  - 程序开了鼠标（yazi、tmux/byobu、`less --mouse`、vim `mouse=a`）：发鼠标滚轮事件；
  - 其它全屏程序（man、less）：发上/下方向键；
  - 普通 shell：在本地回看最近 256 行输出，有新输出或一按键就回到底部。
- **长按终端区 0.5 s 再拖动 = 选择文字**，松手复制到剪贴板（蜂鸣器轻响一声）；Fn 页的 Paste 粘贴。

## 屏幕旋转和字号

- 按 IMU 自动横竖屏（四个方向），平放时保持不变。
- 锁定：Fn 页的 `Rot` 键（锁在当前方向 / 恢复自动），或 `rotate lock`、`rotate 0|90|180|270`、`rotate auto`。
- 字号：`font 8|10|12|14|16`、`font +`/`font -`，或 Fn 页的 A-/A+。字号和旋转设置掉电不丢。

## 图片（Sixel）和 yazi

- 支持 Sixel：yazi 的图片 / PDF / 视频预览、`chafa -f sixel`、`img2sixel`、`timg -ps` 都能在 SSH 里直接显示。图片按有序抖动画成 16 级灰，贴在光标所在的字格上；这些字格之后有变化（比如 yazi 换文件时清空预览区）就按文字重画，图片随之消失。
- 终端对 DA1 回答 `?62;4;22c`（4 = Sixel），对 XTVERSION 回答 `PaperTerminal`，并回答 `CSI 14/16/18 t`（像素尺寸）。yazi 靠这几项决定用 Sixel 以及图片该缩放到多大，**不需要额外配置**。
  - 如果 yazi 还是不显示图片：远端运行 `yazi --debug`，看输出里检测到的图片适配器（adapter）是不是 Sixel；`TERM` 应该是 `xterm-256color`，不要在远端设置会改变检测结果的 `TERM_PROGRAM` 等变量。
- 远端需要相应工具：PDF 预览要 `pdftoppm`（poppler），视频要 `ffmpegthumbnailer`。
- 经 tmux/byobu 时，Sixel 需要 tmux 3.4+ 编译时带 Sixel 支持或打开 passthrough（`set -g allow-passthrough on`），目前没有测试过。

## 剪贴板（OSC 52）

设备有一个剪贴板：触摸选择、远端程序用 OSC 52 写入都会放进去；Fn 页的 **Paste** 把它粘贴到当前会话（程序支持时用括号粘贴），`clip` 查看或设置。出于安全考虑，远端**读取**剪贴板（OSC 52 `?`）会被拒绝。

- **shell 里复制一段文字**，在远端的 `~/.bashrc` / `~/.zshrc` 加：
  ```sh
  # usage: some-command | pcopy
  pcopy() { printf '\033]52;c;%s\a' "$(base64 | tr -d '\n')"; }
  ```
- **tmux**：`~/.tmux.conf` 里 `set -g set-clipboard on`，copy-mode 选中的内容就会经 OSC 52 送到设备。tmux 里用 pcopy 时改用 `tmux load-buffer -w -`（tmux 3.2+），比如 `some-command | tmux load-buffer -w -`。
- **Neovim** 0.10+：只用 OSC 52 复制（读取会被拒绝，所以粘贴用 Neovim 自己的寄存器），在 `init.lua` 里：
  ```lua
  local osc52 = require('vim.ui.clipboard.osc52')
  local function reg() return vim.split(vim.fn.getreg('"'), '\n') end
  vim.g.clipboard = { name = 'OSC 52', copy = { ['+'] = osc52.copy('+'), ['*'] = osc52.copy('*') },
                      paste = { ['+'] = reg, ['*'] = reg } }
  ```
  然后 `"+y` 复制到设备的剪贴板。

## 阅读器（view）

- 支持 `.txt`、`.md`、`.epub`、`.cbz`、图片（`.jpg`/`.png`/`.webp`，翻页就是同一目录里的上一张/下一张），文件放在 microSD 卡（FAT32）或已保存的 SSH 主机上；`.pdf` 只能在 SSH 主机上（由主机渲染）。
  - `view`：打开全屏书架，先是最近读过的书，再是当前目录（没 `cd` 过就是 `/books`，没有就根目录）里的书。点一本开始读（也可以用方向键和回车），点文件夹就进入。按住一本最近读过的书（或按 `d`）可把它从列表里移除，文件和阅读位置都保留。`Aa` 打开排版设置（包括旋转）。关掉书会回到书架，点 Close 回到命令行。
  - `view 漫画/`：在终端里列出目录；之后 `view 3` 打开第 3 项。
  - `view 三体.txt`：先找当前目录，再找 `/books/三体.txt`、`/三体.txt`。
  - `view myserver:~/Books/`：列出主机 `myserver`（`host add` 保存的名字，跳板机照常生效）上的目录；`view myserver:~/Books/a.epub` 打开。
- txt 可以是 UTF-8、带 BOM 的 UTF-16 或 GBK/GB18030（自动识别）。“第一章……”“第三回……”这样的行当作章节标题，另起一页；Project Gutenberg 那种硬换行的英文会重新排版。
- Markdown：标题、粗体、列表（包括任务列表）、引用（也包括 GitHub 的 `> [!NOTE]` 提示框）、代码块和行内代码、脚注、表格都会排出来；链接显示文字；开头的 front matter（`---` 包起来的 YAML）、HTML 注释和图片（包括徽章）不显示。竖屏放得下的表格用等宽字体按列对齐，太宽的表格每行变成一段（`• 第一格 — 表头: 内容 · ...`）。EPUB 按 spine 顺序读，保留段落和标题，图片跳过。
- Emoji（`full`）：用 Noto Emoji 的黑白线稿按正文字号画出来，阅读器能显示的格式都支持（txt、md、epub、HTML、网页、书名）。组合 emoji 和手机上一样拼起来：👨‍💻、🏳️‍🌈、国旗（画成带国家代码的小旗）、键帽 1️⃣；肤色统一画成默认肤色。默认按文字显示的符号（© ↔ ☺ ♥）后面跟了 U+FE0F 才画成 emoji。数据放在单独的 flash 分区里，没有这份数据时 emoji 显示成方框。
- 字体：中文用 efont，英文用 FreeSerif（比例字体）。字号 16–44 像素共 12 档；断行遵守中文标点规则，两端对齐，中文段首空两格。
- CBZ：JPEG/PNG/WebP 页按文件名的自然顺序（`p2` 在 `p10` 前），缩放到全屏，做色调映射后抖动到 16 级灰：全局对比度拉伸和局部对比度（以约 128 px 的块做 CLAHE）各占一半，暗部和亮天空的细节保留下来，白纸仍是白的。普通图片、PDF 页、网页图片和关机封面也一样。远程 CBZ 用主机上的 `unzip -p` 一页一页取（没有 unzip 就整个下载，限 6 MB）。不支持渐进式 JPEG。WebP 支持有损和无损，透明部分显示为白色；不支持动画 WebP。
- PDF：主机上要有 poppler（`pdfinfo`、`pdftoppm`；Debian 的 `poppler-utils`，macOS 的 `brew install poppler`）。每页由主机按屏幕尺寸渲染成灰度 PNG 再传过来，看当前页时后台预取下一页。
- 文件整个读进 PSRAM，txt/md/epub 上限 6 MB。

**翻页和手势**（按手指按下的位置算）

| 操作 | 作用 |
|---|---|
| 点左边 1/3 | 上一页 |
| 点其余地方 | 下一页 |
| 点正中间或屏幕顶边 | 菜单 |
| 左滑 / 上滑 | 下一页 |
| 右滑 / 下滑 | 上一页 |
| 从顶边往下拉 | 菜单 |
| 按住 0.6 s | 加书签 / 去掉书签（右上角出现折角） |

设置里可以把点按改成“全部向前”或“右边 = 后退”（左手）。页面刚刷新的 0.15 s 内松开的点按不算，防止连翻两页。

**键盘**（触摸键盘收起后用 USB 键盘 `host/ptkeys.py`，或接硬件键盘的版本）

| 键 | 作用 |
|---|---|
| → ↓ PgDn 空格 回车 `n` `j` `l` | 下一页 |
| ← ↑ PgUp 退格 `p` `k` `h` | 上一页 |
| Home / `g`，End / `G` | 第一页 / 最后一页 |
| `]` `.` `>`，`[` `,` `<` | 下一章 / 本章开头（再按是上一章）；漫画和 PDF 是前后 10 页 |
| 数字 + 回车，数字 + `%` | 跳到第 N 页 / 百分之 N |
| `t` 或 `c` | 目录 |
| `b`，`B` | 加/去书签，书签列表 |
| `+` / `-` | 字号 |
| `s` | 排版设置 |
| `m` 或 Tab | 菜单 |
| `o` | 最近读过的书 |
| `r` | 闪屏全刷 |
| `q` 或 Esc | 退出 |

- **菜单**（底部面板）：书名、当前章节、页码和百分比；进度条（点哪里跳到哪里，小刻度是各章开头）；按钮：上一章、目录、书签、书签列表、下一章、退出、最近的书、`A-`/`A+`、`Aa`（排版设置）、关闭。图片、CBZ 和 PDF 的菜单里有 `Rotate`，每点一次把屏幕转 90°。
- **排版设置**：字号、行距（1.2–2.0 倍）、左右页边距、闪屏全刷间隔（每 1/3/5/10/15/20/30 页或从不）、点按方式、旋转。改一项，页面马上按新设置重排；对所有书生效。旋转每次转 90° 并固定在那个方向（和键盘上的旋转锁一样，`rotate auto` 恢复跟随设备方向）；阅读器里屏幕不会自己跟着设备转。
- **目录**：EPUB 用书里的目录（EPUB 3 nav 或 EPUB 2 NCX）；不到 3 条时改用正文里的标题和章节行。txt 用识别出的章节行，Markdown 用标题。
- **书签**存在芯片内部闪存（LittleFS），文字书记字节位置，换字号、换方向后仍指向同一段文字。**阅读位置**和最近 12 本书记在 NVS 里。
- **排版和刷新**：当前位置的页立刻排出来，页码表在后台继续排（几秒内完成，期间总页数前带 `~`）。文字页先快速刷新，停 2.5 s 后重刷成 16 级灰；按设置的间隔闪屏全刷去残影。

## 浏览器（web）

- `web example.com`：打开网址（不写 `http://` 就用 `https://`）；`web 电子纸 原理`：不像网址的输入用 DuckDuckGo 的无 JavaScript 版搜索；只输入 `web`：回到上次的页面。
- 网页转成纯文字，用阅读器显示：翻页、字号、目录、进度条都和看书一样。保留标题、段落、列表、引用、预格式文本；表格每行一段；有 alt 的图片显示成 `[img: 说明]`。
- 链接文字后面加编号，例如 `电子纸[12]`。跟随链接：输入编号再按回车（或先按 `f`），点一下编号 `[12]`，或者菜单里的 “Links” 列表。
- 编码：UTF-8；GBK/GB2312/GB18030、ISO-8859-1/Windows-1252 自动转换。
- Markdown（地址以 `.md` 结尾，或者 `text/markdown` 页面）按 `.md` 书的方式显示，链接带编号；github.com 上的文件页面（`.../blob/<分支>/README.md`）会改从 raw.githubusercontent.com 取原文件，README 读起来更清楚。
- 纯文本按 txt 显示；JPEG/PNG/WebP 全屏显示；EPUB/PDF/CBZ/ZIP 会问要不要存到 microSD 卡的当前目录，之后用 `view` 打开。
- 不校验证书（设备上没有 CA 证书），最多跟随 8 次重定向，每页最多读 2 MB。加载时按 `q`、Esc、Ctrl-C 或点屏幕停止。前进/后退历史最多 40 页。
- 不支持：JavaScript、Cookie 和登录、表单提交（搜索除外）、页面里的图片。

| 键 | 作用 |
|---|---|
| 数字 + 回车（或 `f` 再输数字） | 跟随第 N 个链接 |
| 数字 + `%` | 跳到百分之 N |
| 退格 / `h`，`l` | 后退，前进 |
| `u` | 输入新网址（有空格就当搜索） |
| `/` | 新的搜索 |
| `r`，`R` | 重新加载，闪屏全刷 |
| `L` 或 `o` | 链接列表 |
| `q` | 退出浏览器 |

## 文件、scp、命令历史

- 不带 `主机名:` 的路径都在 microSD 卡上，相对路径从当前目录（`cd`）算起；提示符显示当前目录，如 `pt:/books>`。
- `scp` 通过 SSH 执行 `cat`（远端不需要 sftp），支持跳板机；`~/` 开头的远端路径展开成家目录。`scp -r` 用 tar 流传目录（远端要有 `tar`），macOS 的 `._*` 和 `.DS_Store` 不下载。两台主机之间复制经过设备内存（几 MB 以内）。
- `wget` 下载到卡上（https 不校验证书），`curl` 是同一个命令。
- `cp` 的一边是 `主机名:路径` 时等于 `scp`。
- **命令历史**（像 zsh）：存在卡上的 `/.pt_history`，开机读回最近 300 条；↑/↓ 按已输入的开头搜索，Ctrl-R 增量搜索，`!!`、`!n`、`!-n`、`!前缀` 重复执行。空格开头的命令、`wifi <ssid> <密码>` 这样带密码的行和带多余参数的 `lock` 命令不记录（在提示符下输入的密码本来就不在命令行里），连续重复只记一次。没有卡（或 lite 版）时只保存在内存里，重启后清空。

## 电源键、关机和封面

- **省电**（自动，命令行和阅读器里都有）：最后一次输入、SSH 输出或屏幕更新 1 秒后，CPU 从 240 MHz 降到 80 MHz，主循环从每 1 ms 改成每 25 ms 查看一次；一有触摸或按键立刻恢复全速。没有 SSH 会话且 10 秒没有输入时，WiFi 改用更深的 modem sleep（隔几个 beacon 才醒一次）。`status` 会显示 CPU 频率和处在 80 MHz 的时间比例。
- **待机**：10 分钟没有输入（`standby <分钟>` 修改，`standby off` 关闭，`standby now` 立即待机）就关掉 WiFi，芯片进入浅睡眠；屏幕保持原来的内容，状态栏显示 `standby`。碰一下屏幕就醒（这一下不会被当成按键），WiFi 几秒内重新连上。阅读器打开 microSD 卡上的书（或在书架页面）时也一样：书页原样保留，唤醒的那一下不会翻页。有 SSH 会话、正在运行其他命令或全屏页面（通过网络读的书或网页、番茄钟页面、scp 等）、番茄钟正在计时、USB 连着电脑或正在充电时不会待机，`status` 里能看到 USB 的检测结果。连着电脑时用 `standby now` 待机，USB 串口可能会断开，重新插一下线才恢复。
- `poweroff`（或 `shutdown`、`off`）：先显示封面，再切断电池电源；插着 USB 时板子关不掉，就进深度睡眠待机，封面留在屏幕上，再按电源键开机。
- **电源键 = 开关机**：PaperS3 的电源键软件读不到，运行中按下会让整机断电重启。固件在 NVS 里记一个“运行中”标记，开机时发现标记还在、而且是上电复位，就当作按了电源键：显示封面后关机。副作用：电池耗尽后第一次开机会先完成这次“关机”，需要再按一次电源键。`status` 的 “last boot” 显示上次开机的原因。
- `cover <图片>` 或 `cover myserver:~/pic.jpg`：设置关机封面（JPEG/PNG/WebP，按图片横竖自动选方向），存在芯片闪存里（LittleFS），不需要 SD 卡；只输入 `cover` 会预览关机时显示的画面（按任意键关闭），然后说明来源；`cover off` 恢复默认的文字卡片。墨水屏断电后画面一直保留。
- `cover auto myserver:~/cover.png`：每次 `poweroff` 时，设备会通过 SSH 从这台已保存主机的这个路径读取图片作为封面（最多约 15 秒）；读取失败就沿用上一张。那张图片怎么更新由你自己决定。`cover auto off` 关闭。按电源键关机也一样会更新（要先重新连 WiFi，所以稍慢一些）。
- [锁](#锁)开着时，关机改为显示**锁屏封面**，并且跳过 `cover auto`，锁着的设备不会露出普通封面的内容。`cover lock <图片>` 或 `cover lock myserver:~/pic.jpg` 设置它（和封面一样存在闪存里，单独一个文件），`cover lock show` 预览，`cover lock off` 恢复默认卡片。锁关着时一切照旧。`cover` 会同时显示两者的状态。

## 番茄钟

```
pomo                 全屏计时器（也可以写 pomodoro）
pomo status          状态、今天完成的个数和设置
pomo start [分钟]    开始一个工作时段（默认 25 分钟；给了分钟数只对这一次有效）
pomo pause | resume  暂停 | 继续
pomo skip            立即结束当前阶段，进入下一个
pomo stop            停止
pomo set 25 5 15 4   工作、短休息、长休息（分钟），每几个工作时段后长休息
pomo sound on|off    每个阶段结束时蜂鸣（默认开）
```

- 计时在后台进行：控制台、SSH 会话里、锁屏后面都一样。状态栏显示阶段、剩余分钟和第几个时段，例如 `work 24m 2/4`。一个阶段结束后自动开始下一个：蜂鸣器响（工作结束 3 声高音，休息结束 2 声低音），状态栏上的框变黑 20 秒，控制台里打印一行提示。
- `pomo`：大号 `mm:ss`、进度条、结束时间和四个触摸按钮（Start/Pause/Resume、Skip、Stop、Close）。按键：空格暂停/继续，`s` 跳过，`x` 停止，`q` 或 Esc 关闭；关闭后计时继续。阶段切换时整屏闪一下。
- 每天完成的工作时段按日期计数（存在 NVS）。计时本身只在内存里：关机或待机后停止。

## 锁

用 PIN 或密码防止别人使用终端。锁开着时，每次开机都先要求输入，而且在连 WiFi 之前；输对之前控制台和 SSH 都不能用。在锁屏界面按电源键照样直接关机（显示锁屏封面）。

```
lock                 状态：开/关、PIN 还是密码、输错次数、剩余锁定时间
lock on              打开（还没有设置时先设置一个）
lock off             关闭（要输入当前的 PIN/密码）
lock passcode        修改（先输入当前的，再设新的）
lock clear           删除 PIN/密码（先 lock off；要输入当前的）
lock now             立即锁屏（Fn 页的 Lock 键一样）
```

- 两种：**PIN**（4–16 位数字）或**密码**（6–32 个字母和数字，至少一个字母）。`lock on` 和 `lock passcode` 先问类型，再输两遍新的（输入一次、再确认一次；两次不一致会重新要求输入，最多 3 次）。输入时不显示（每个字符一个 `*`），不能写在命令行上，也不会进命令历史。
- **PIN**：锁屏是一个大数字键盘（1–9、⌫、0、OK），横竖屏都可以。**密码**：触摸键盘上方一个打码的输入框。两种都可以用电脑通过 USB 输入（`host/ptkeys.py`）；Enter 确认，Backspace 删除。
- 触摸键盘 Fn 页的 **Lock** 键立即锁屏；锁没开时，它在控制台里启动 `lock on`。正在进行的 SSH 会话留在锁屏后面，解锁后继续。
- **输错**：前 5 次不受限；之后每输错一次锁定 1 分钟，再错 5 分钟，再错 15 分钟，以后每次 60 分钟。锁屏上显示还剩几次机会和倒计时。错误次数和剩余时间存在闪存里，重启或断电都不会清零（倒计时只在开机时走）。输对一次就清零。`lock off` / `lock passcode` 时输错也算。
- NVS 里只存随机盐和 PIN/密码的多轮 SHA-256，从不保存 PIN/密码本身。
- 忘了：擦除整个 flash 重新刷机（见[安装](#安装)），WiFi、设备密钥和主机列表也会一起清掉。
- 锁只是挡住别人用终端，闪存没有加密：拿到设备和 USB 线的人仍然可以重新刷机或读出存着的设置。

## 从源码编译

```sh
pipx install platformio            # 或 pip install platformio
git clone https://github.com/Kymer0615/paper_terminal.git
cd paper_terminal
pio run -e full -t upload          # USB-C 连电脑；第一次会下载工具链和库
pio run -e lite -t upload
pio run -e full -t mergebin        # dist/paper_terminal-full.bin：单个镜像，从 0x0 开始写
pio device monitor                 # USB 串口（日志、控制台镜像）
```

版本锁定：espressif32 6.9.0（Arduino-ESP32 2.0.x），M5Unified 0.2.29，M5GFX 0.3.0，LibSSH-ESP32 5.10.0。分区表：`full` 用 `partitions_full.csv`（0x10000 处 app 6.25 MB，0x650000 处 `emoji` 数据 2 MB，spiffs 3.4 MB；固件没有 OTA 升级，所以去掉了第二个 app 分区）；`lite` 仍用 Arduino 的 `default_16MB.csv`（app 6.25 MB ×2，spiffs 3.4 MB）。两张表里 NVS、spiffs、coredump 的位置相同，换表不会丢设置。`pio run -e full -t upload` 会顺带把 `assets/emoji.bin` 写进 emoji 分区（`tools/emoji_image.py`）。

### 功能开关

功能是编译期开关（`src/term/features.h`），在 `platformio.ini` 里用 `-D` 设置；`help` 和 Tab 补全只列出编进去的命令。

| 开关 | 内容 | 依赖 | full | lite |
|---|---|---|---|---|
| `PT_NETTOOLS` | `ping`、`nslookup`、`scp`（含 `-r`）、`wget` | 下载目标在 microSD 卡（卡的挂载代码总是在） | 1 | 0 |
| `PT_SDFILES` | `cd pwd ls cat cp mv rm mkdir df`；命令历史存到卡上 | — | 1 | 0 |
| `PT_VIEW` | 阅读器 `view` | — | 1 | 0 |
| `PT_WEB` | 浏览器 `web` | 需要 `PT_VIEW` | 1 | 0 |
| `PT_SIXEL` | Sixel 图片（关掉后 DA1 也不再声明 Sixel） | — | 1 | 1 |
| `PT_COVER` | 自定义关机封面 `cover`（`poweroff` 和默认卡片总是在） | — | 1 | 0 |
| `PT_CLIPBOARD` | 剪贴板：触摸选择、OSC 52、Paste 键、`clip` | — | 1 | 1 |
| `PT_LOCK` | 锁屏 `lock`、Lock 键、`cover lock`（需 `PT_COVER`） | — | 1 | 1 |
| `PT_POMODORO` | 番茄钟 `pomo` | — | 1 | 1 |
| `PT_FONTS_ALL` | 5 种字号；0 = 只有 12×24 和 16×32 | — | 1 | 0 |
| `PT_BBQ20KBD` | BBQ20KBD I2C 键盘（源文件不在本仓库，见下） | — | 0 | 0 |
| `PT_DEBUG` | 开发用命令 `bench`、`mirror` | — | 0 | 0 |

microSD 挂载（`sdcard.cpp`）和图片解码（`picture.cpp`）是共用的小模块，不单独设开关，没用到时链接器会去掉。各开关互相独立（除了 `PT_WEB` 需要 `PT_VIEW`）。

自定义版本：在 `platformio.ini` 里继承一个环境再换开关，例如不要浏览器：

```ini
[env:noweb]
extends = env:full
build_unflags = -DPT_WEB=1
build_flags = ${env:full.build_flags} -DPT_WEB=0
```

实测大小（app 分区 6,553,600 字节）：

| 组合 | app 大小 |
|---|---|
| `full` | 5,839,961（89.1%） |
| `lite` | 4,396,269（67.1%） |
| full 去掉 `PT_WEB` | 5,766,145 |
| full 去掉 `PT_VIEW` + `PT_WEB` | 5,597,549 |
| full 去掉 `PT_NETTOOLS` | 5,769,577 |
| full 去掉 `PT_SDFILES` | 5,786,605 |
| full 去掉 `PT_COVER` + `PT_CLIPBOARD` + `PT_SIXEL` | 5,784,893 |
| lite 去掉 `PT_SIXEL` + `PT_CLIPBOARD` | 4,350,417 |
| lite 加 `PT_SDFILES` + `PT_COVER` + `PT_DEBUG` | 4,448,193 |
| lite 加 `PT_VIEW` | 4,603,137 |

大头是字体（5 种字号的点阵共约 2.1 MB，`PT_FONTS_ALL=0` 省约 1 MB）、efont 中文字库、libssh/mbedTLS 和 WiFi。

### BBQ20KBD

固件原本也支持接在背面 HC1.25-4P 口的 BBQ20KBD 键盘（I2C：SDA = G2，SCL = G1）。相关源文件（`keyboard.*`、`keymap.*`、`keymap_default.h`）没有放进这个仓库；代码里所有相关路径都在 `#if PT_BBQ20KBD` 里，放回这些文件并设 `-DPT_BBQ20KBD=1` 即可恢复。开关关闭时触摸键盘的行为和“没接硬件键盘”完全一样，屏幕方向只跟随 IMU 和旋转锁。

### 重新生成字体

`src/term/font_*.cpp` 是生成的，已经提交，平时不需要重新生成。改了 `tools/mkfont.py` 以后：

```sh
pip install -r tools/requirements.txt
sh tools/fetch_fonts.sh                # 下载字体到 fonts/（不提交）
python3 tools/mkfont.py --all --preview /tmp/preview.png
```

`assets/emoji.bin`（emoji 分区的数据）也是生成好提交的；`python3 tools/mkemoji.py` 会用 `fetch_fonts.sh` 下载的 Noto Emoji 字体和 Unicode 的 `emoji-test.txt` 重新生成它（还需要 HarfBuzz 的 `hb-shape`，例如 `brew install harfbuzz` 或 `apt install libharfbuzz-bin`）。

字体来源和许可证见 [`fonts/LICENSES.md`](fonts/LICENSES.md)（英文）：Fira Mono（Nerd Fonts 版）、DejaVu Sans Mono / DejaVu Sans、Noto Sans Symbols / Symbols 2 / Math，都可以自由再发布。`rd_gbk.cpp`（GBK 码表）由 `tools/mkgbk.py` 生成。

结构说明见 [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)（英文）。

## 已知限制和排错

- **刷完没反应 / 屏幕不变**：芯片停在 ROM 下载模式。长按电源键关机，拔掉 USB 再插上，短按电源键开机。
- **第一次刷机连不上**：USB 连着电脑，长按电源键直到背面的灯闪红色（进入下载模式），再刷。
- **按电源键后先关机了**：这是设计行为（见[电源键](#电源键关机和封面)）；电池耗尽后第一次开机需要再按一次。
- **`ssh` 提示主机密钥变了**：确认服务器确实换了密钥后 `forget host:port`，再连一次。
- **服务器拒绝认证**：检查 `pubkey` 的整行是否加进了 `authorized_keys`（一行，不能断开）；只支持公钥认证，不支持密码登录。
- **WiFi**：只支持 2.4 GHz。支持个人网络（WPA/WPA2/WPA3 密码）和用户名加密码登录的 WPA2-Enterprise 网络（见[企业 WiFi](#企业-wifieduroam)）；不支持需要网页登录的网络。`wifi` 查看状态、已保存的网络和最近的错误，`scan` 列出网络。
- **https 不校验证书**（`wget`、`web`）：设备上没有 CA 证书库，只适合看公开内容，不要用来下载需要保证完整性的东西。SSH 不受影响（主机密钥有检查）。
- **时钟**：时间来自 NTP，连上 WiFi 后才有；默认 UTC，用 `tz` 设置时区（见[时区](#时区)）。
- **残影**：Fn 页的 Rfsh 或 `refresh` 闪屏全刷；`epd 20` 之类加长帧周期会更干净但更慢。
- **显示卡顿**：USB 串口会打印超过 100 ms 的界面循环耗时（`[slow ...]`）。电脑接着 USB 但没有程序读串口时，串口输出会被丢弃，不会卡住设备。
- 不支持：Mosh、SSH 端口转发、X11、密码登录、ssh-agent、多个会话同时开。
- 阅读器不支持渐进式 JPEG，EPUB 的图片不显示；浏览器不支持 JavaScript。
- tmux 里的 Sixel 没有测试过。

## 开发者工具

`host/` 里是通过 USB 串口用的小工具（`pip install -r host/requirements.txt`）：

```sh
python3 host/ptkeys.py            # 电脑键盘当 PaperS3 的键盘，Ctrl-] 退出
python3 host/ptkeys.py --send "status"   # 发送一行命令并打印输出
python3 host/ptshot.py -o s.png   # 截取当前画面（墨水屏波形之前的帧缓冲）
```

USB 串口上，NUL 字节开头的是开发用的钩子：`\0S` 截屏（`ptshot.py` 用），`\0T` + x(u16) + y(u16) + 状态(u8) 模拟触摸；`PT_BBQ20KBD` 版本另有 `\0K`（模拟键盘事件）和 `\0M`（上传键位表）。

## 许可证

本项目代码：MIT（见 [`LICENSE`](LICENSE)，可以按需要更改）。第三方部分保留各自的许可证，见 [`THIRD_PARTY.md`](THIRD_PARTY.md)：libvterm（MIT）、`src/epd` 的墨水屏驱动（源自 M5GFX / LovyanGFX 的 Panel_EPD，FreeBSD）、LibSSH-ESP32（LGPL-2.1）、M5Unified / M5GFX（MIT）、efont（BSD-3-Clause）、FreeSerif / FreeSans（GPLv3 + 字体例外）、字体（OFL 1.1 / Bitstream Vera），等等。
