# PaperTerminal

English | [简体中文](README.zh-CN.md)

A **standalone SSH terminal** for the [M5Stack PaperS3](https://docs.m5stack.com/en/core/PaperS3)
(ESP32-S3 with a 4.7" 960×540 e-ink touch screen): WiFi + libssh + libvterm, drawn straight onto
the e-ink panel, with no computer or Raspberry Pi in between.

![Local console and touch keyboard](docs/images/console.png)

```
pt> ssh myserver
user@myserver:~$ yazi            ← Sixel previews of pictures / PDFs
user@myserver:~$ exit
[connection closed]
pt> view                         ← the books screen: tap one to read
```

![Reader](docs/images/reader.png)

## Contents

- [Features](#features)
- [Hardware](#hardware)
- [Installation](#installation)
- [Quick start](#quick-start)
- [Command reference](#command-reference)
  - [Cloudflare Tunnel](#cloudflare-tunnel)
  - [Enterprise WiFi (eduroam)](#enterprise-wifi-eduroam)
  - [Several networks](#several-networks)
- [Touch keyboard](#touch-keyboard)
- [Screen rotation and font size](#screen-rotation-and-font-size)
- [Pictures (Sixel) and yazi](#pictures-sixel-and-yazi)
- [Clipboard (OSC 52)](#clipboard-osc-52)
- [Reader (view)](#reader-view)
- [Browser (web)](#browser-web)
- [Files, scp, command history](#files-scp-command-history)
- [Power button, power off and cover](#power-button-power-off-and-cover)
- [Pomodoro](#pomodoro)
- [Lock](#lock)
- [Building from source](#building-from-source)
- [Known limitations and troubleshooting](#known-limitations-and-troubleshooting)
- [Developer tools](#developer-tools)
- [License](#license)

## Features

- **SSH**: the device's own ed25519 key; saved hosts, optionally reached through a jump host (ProxyJump) or a Cloudflare Tunnel (no cloudflared needed); the host key is confirmed on first connect, and a changed key is refused afterwards. SSH I/O runs in its own task, so the UI stays responsive on a slow network or through a jump host.
- **Terminal**: xterm-256color via libvterm: alternate screen, mouse reporting, bracketed paste, reflow on resize, 256 lines of local scrollback.
- **E-ink**: every change goes out at once as a 1-bit fast update (about 30 ms per keystroke); after about 1.2 s of quiet, areas with gray or with many accumulated fast updates are redrawn once in 16 grays.
- **Fonts**: 12×24 pixel cells (80×22 in landscape), switchable to 8×16, 10×20, 14×28 or 16×32; box drawing, blocks, Powerline and Braille are drawn by code so neighbouring cells join seamlessly; CJK uses M5GFX's efont.
- **Touch keyboard**: three pages (letters, digits and symbols, function keys); Shift/Ctrl/Alt work one-shot, locked or held as a chord; swipe on the terminal to scroll, long-press and drag to select text.
- **Automatic portrait/landscape** (IMU), can be locked.
- **Sixel pictures**: yazi, chafa, img2sixel, timg and others.
- **Clipboard**: touch selection, remote OSC 52, a Paste key, the `clip` command.
- **Pomodoro**: a background timer in the status bar with a beep at each phase change, and a full-screen timer page.
- **Lock**: a PIN or password asked for at start-up and whenever you lock the screen, with lockouts after repeated wrong attempts.
- The full build adds: an **e-book reader** (txt/md/epub/cbz/pictures, PDF rendered by the SSH host), a **text web browser**, `ping`/`nslookup`/`scp`/`wget`, microSD **file commands**, **command history** stored on the card, and a custom **power-off cover**.

## Hardware

- One **M5Stack PaperS3** is all you need (ESP32-S3R8, 16 MB flash, 8 MB PSRAM, 4.7" 960×540 e-ink touch screen, built-in battery, IMU and buzzer).
- A **microSD card** (FAT32) is optional: the reader, file commands, scp/wget downloads and saved command history need it. Without a card those features say "no microSD card"; everything else works.
- A USB-C cable for flashing and charging.

## Installation

Pick one of three ways. The firmware comes in two variants:

| Variant | Contents | Size (app) |
|---|---|---|
| `full` (recommended) | All features, 5 font sizes; emoji in the reader (0.86 MB of data in its own partition) | about 5.8 MB |
| `lite` | SSH terminal + touch keyboard + Sixel + clipboard + command history (memory only), 12×24 / 16×32 fonts | about 4.4 MB |

1. **Web installer**: open <https://kymer0615.github.io/paper_terminal/> in desktop Chrome or Edge, connect the PaperS3 over USB-C and click "Install". It writes the bootloader, partition table and app separately, so an update (without "erase") keeps your settings. See [`docs/README.md`](docs/README.md).
2. **Flash the image yourself**: from the [Releases](https://github.com/Kymer0615/paper_terminal/releases), with `pip install esptool`:
   * first install: `paper_terminal-full.bin` (or `-lite`), a single merged image written from address 0. It also overwrites the settings area, so **do not use it for updates**:
     ```sh
     esptool.py --chip esp32s3 write_flash 0x0 paper_terminal-full.bin
     ```
   * update: `paper_terminal-full-app.bin`, the app alone, at 0x10000 (settings kept), and for `full` the emoji data `paper_terminal-emoji.bin` at 0x650000:
     ```sh
     esptool.py --chip esp32s3 write_flash 0x10000 paper_terminal-full-app.bin 0x650000 paper_terminal-emoji.bin
     ```
     The emoji data needs the `emoji` partition, which came with a new partition table (see the [changelog](CHANGELOG.md)). A device installed before that gets the table from one install with the web installer (settings kept) or the single image; until then the app image still works, and emoji are drawn as boxes. `status` says whether the emoji data is there.
   M5Burner works too, once the firmware is listed there (see [`docs/M5BURNER.md`](docs/M5BURNER.md)). It writes the single image, so it clears the settings every time: use it for the first install, and the web installer or the app image for updates.
3. **Build from source**: see [Building from source](#building-from-source), `pio run -e full -t upload`.

**First flash** (the device still runs the factory firmware): the tool may not be able to reset the chip by itself. With USB connected to the computer, hold the power button until the LED on the back blinks red, then start flashing.

**After flashing** the chip often stays in ROM download mode and the screen does not change: **long-press the power button to switch off, unplug and replug USB, then short-press the power button to start**. Later flashes usually need no button presses.

When upgrading, do not erase the whole flash (`erase_flash`, or "erase" in the web installer): that clears WiFi, the device key, the host list, bookmarks and the cover. The single image (`paper_terminal-*.bin` at 0x0, M5Burner) clears the settings kept in NVS (WiFi, device key, hosts, known host keys, lock, other settings) but not the cover and bookmarks.

## Quick start

After power-on you are at the local console `pt>`. The touch keyboard appears at the bottom of the screen; you can also type on a computer keyboard over USB (`python3 host/ptkeys.py`).

```sh
pt> wifi "MyNetwork"                 # asks for the password (not shown); kept across power-off
pt> keygen                           # create the device's ed25519 key (once)
pt> pubkey                           # show the public key: text and QR code on screen, also on USB serial
```

Add the line shown by `pubkey` to the server's `~/.ssh/authorized_keys`, then:

```sh
pt> host add myserver user@example.com          # for a port other than 22: user@example.com:2222
pt> host add jump user@gateway.example.com
pt> host add lab user@10.0.0.5 via jump         # connect through the jump host "jump"
pt> ssh myserver                                # first time: asks whether to trust the host key, type yes
user@myserver:~$ ...
```

In an SSH session, press Enter and then type `~.` to disconnect (as in OpenSSH; `~~` sends one `~`). The private key is stored only in the device's NVS.

## Command reference

`help` lists only the commands compiled into the current firmware; so does Tab completion.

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
tz [city | detect | utc]           time zone (interactive search, see below)
date                               current date and time
statusbar [on|off]                 status bar at the top: time, SSH host, WiFi, battery
pomo [start | pause | resume | skip | stop | status | set]   pomodoro timer in the status bar; plain pomo: the timer page
lock [on | off | now | passcode | clear]   screen lock with a PIN or password (see Lock)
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
cover lock [<picture> | <host>:<picture> | off]   cover shown instead while the lock is on
```

Line editing: ←/→, Home/End, Ctrl-A/E/B/F/K/U/W, Ctrl-L clears the screen. Tab completes commands, then each command's own arguments: its keywords (`rotate`, `pomo`, `lock`, ...), saved networks for `wifi`, hosts for `ssh`/`host`, recently read books for `view`, `host:` and microSD paths for `scp`, card paths for the file commands, and otherwise what was typed there before (history); with several candidates, press Tab again for a menu. Quote or backslash-escape arguments that contain spaces (`wifi "My Network"`); a quote counts only at the start of a word, so `it's` keeps its apostrophe.

### Cloudflare Tunnel

A server published through a [Cloudflare Tunnel](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/) (reached on a computer with `ProxyCommand cloudflared access ssh --hostname %h`) can be reached from the device directly, without cloudflared: the device opens a WebSocket to `https://<hostname>` and runs SSH inside it, the same protocol cloudflared uses.

```sh
pt> host add home user@ssh.example.com via cloudflare
pt> ssh home
```

- The port is not used (the tunnel's ingress rule decides where SSH goes); it only keys the saved host key.
- The https certificate is not checked (no CA store on the device). SSH's own host key check (trust on first use) still detects a man in the middle.
- If the hostname is protected by **Cloudflare Access**, the device cannot do the browser login: create a service token in Cloudflare Zero Trust, allow it in the application's policy (action *Service Auth*), and store it with `host token home` (asks for the client ID and the secret, not shown). `host token home clear` removes it. Without Access no token is needed.
- `scp`, `view host:path` and `cover auto` work the same way. A host behind the tunnel can be the jump host for others, e.g. a machine on a private network (ZeroTier, Tailscale, a LAN) that only it can reach: `host add desk user@10.147.17.5 via myserver`. A host reached via cloudflare cannot itself have a jump host.
- Without Access, anyone who knows the hostname can reach your sshd: allow only key logins (`PasswordAuthentication no`). sshd sees every client as coming from cloudflared on localhost, so IP-based tools such as fail2ban do not help there.

### Enterprise WiFi (eduroam)

WPA2-Enterprise networks (802.1X with a username and password, such as eduroam) are joined with `wifi -e`. `scan` marks them `(enterprise: wifi -e)`.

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

- **Method**: PEAP and EAP-TTLS with MSCHAPv2 inside work by default (the server picks which). For TTLS with PAP inside, add `pap`: `wifi -e eduroam pap`. Certificate-only logins (EAP-TLS) are not supported.
- **CA certificate**: your institution's eduroam / IT pages name or offer the CA that signed its RADIUS server certificate. Put it on the microSD card (PEM or DER) and give its path, or paste the PEM text (`-----BEGIN CERTIFICATE-----` ...) followed by an empty line, e.g. over USB serial; it is stored with the settings, so the card is not needed later. A certificate that does not parse (cut short, damaged) is refused. Without one, the server is not checked and a fake access point with the same name could capture the password: the command warns about this. The server name in the certificate is not checked (the framework's supplicant cannot), only that the CA signed it; a private CA (as many institutions use) is therefore safer than a public one.
- **Outer identity**: sent unencrypted before the TLS tunnel. Many institutions recommend `anonymous@<realm>`; Enter uses the username.
- `wifi` shows the saved login (not the password), whether the server is checked and, when not connected, the last error. It is saved next to your other networks (see below).
- Only 2.4 GHz access points can be used.

### Several networks

Every network you join with `wifi` or `wifi -e` is kept (up to 20), the most recently joined first. At power-on the device joins the most recent one; when that one is not in range (or does not connect within 10 s) it scans and joins the strongest saved network it can see, and while none is around it looks again every minute. `wifi` lists them (`*` marks the one connected); `wifi "<ssid>"` and Enter at the password prompt switches to a saved one now; `wifi -d "<ssid>"` forgets one.

### Time zone

Set it once so the clock (reader status line, `date`) shows local time; summer time switches
automatically. The clock itself comes from NTP whenever WiFi connects.

```
tz                 show the current zone and time, then ask: type a city, country or zone
                   (london, 上海, tokyo, new york, Europe/Berlin ...), 'detect', or Enter to keep it
tz <city>          search directly; one match is set at once, several are listed to pick by number
tz detect          look up the zone of this network's public IP (asks before setting it)
tz utc             back to UTC
tz <POSIX rule>    set a rule directly, e.g. tz CET-1CEST,M3.5.0,M10.5.0/3
date               current date, time and zone
```

- About 80 zones are built in, covering every continent, with English and Chinese city names.
  A city that isn't listed: search for a nearby big city or the country, or type the POSIX rule.
- `detect` sends the device's public IP address to ip-api.com; it is only used when you type it.
  It needs a build with `PT_NETTOOLS` or `PT_WEB`.

## Touch keyboard

- Without a hardware keyboard it is always shown at the bottom of the screen (220 pixels in landscape, 264 in portrait). The terminal shrinks to the rows above it and the line being typed always stays visible; the SSH session is told the new window size.
- Three pages: letters, digits and symbols (`123`), and functions (`Fn`: F1–F12, Ins/Del/Home/End/PgUp/PgDn, `< > ?`, ^C ^D ^Z, Lock, font size A-/A+, rotation lock Rot, full refresh Rfsh, Paste). The bottom row is always Ctrl, Alt, the page key, space, the arrow keys and the hide key.
- Shift / Ctrl / Alt: a tap applies to the next key only; a **long press** (0.5 s) or a double tap locks it, another tap unlocks it. You can also hold it with one finger and tap another key with a second finger. An active modifier is shown inverted; a locked one also gets a white bar underneath.
- Ordinary keys auto-repeat after being held for 0.45 s.
- The key at the bottom right hides the keyboard and gives the terminal the whole screen; tap anywhere to bring it back.
- **Swiping up/down on the terminal scrolls** (finger down = earlier content):
  - apps that enabled the mouse (yazi, tmux/byobu, `less --mouse`, vim `mouse=a`) get mouse wheel events;
  - other full-screen apps (man, less) get Up/Down arrow keys;
  - a plain shell scrolls back locally through the last 256 lines of output; new output or any key press returns to the bottom.
- **Long-press the terminal for 0.5 s, then drag, to select text**; releasing copies it to the clipboard (with a short beep). Paste with Paste on the Fn page.

## Screen rotation and font size

- The screen follows the IMU in all four orientations; lying flat keeps the current one.
- To lock: the `Rot` key on the Fn page (lock the current orientation / back to automatic), or `rotate lock`, `rotate 0|90|180|270`, `rotate auto`.
- Font size: `font 8|10|12|14|16`, `font +`/`font -`, or A-/A+ on the Fn page. Font size and rotation settings survive power-off.

## Pictures (Sixel) and yazi

- Sixel is supported: yazi's picture / PDF / video previews, `chafa -f sixel`, `img2sixel` and `timg -ps` all display directly over SSH. Pictures are drawn in 16 grays with ordered dithering and attached to the cells at the cursor. When those cells change later (for example when yazi clears the preview area on switching files), they are redrawn as text and the picture goes away.
- The terminal answers DA1 with `?62;4;22c` (4 = Sixel), XTVERSION with `PaperTerminal`, and also `CSI 14/16/18 t` (pixel sizes). yazi uses these to choose Sixel and to scale pictures, so **no extra configuration is needed**.
  - If yazi still shows no pictures: run `yazi --debug` on the remote side and check that the detected image adapter is Sixel. `TERM` should be `xterm-256color`; do not set variables such as `TERM_PROGRAM` on the remote side that change the detection.
- The remote side needs the matching tools: `pdftoppm` (poppler) for PDF previews, `ffmpegthumbnailer` for videos.
- Through tmux/byobu, Sixel needs tmux 3.4+ built with Sixel support, or passthrough enabled (`set -g allow-passthrough on`). This has not been tested yet.

## Clipboard (OSC 52)

The device has one clipboard: touch selections and remote programs writing with OSC 52 both put text into it. **Paste** on the Fn page pastes it into the current session (as bracketed paste when the program supports it), and `clip` shows or sets it. For security, remote **reads** of the clipboard (OSC 52 `?`) are refused.

- **Copy text from the shell**: add this to `~/.bashrc` / `~/.zshrc` on the remote side:
  ```sh
  # usage: some-command | pcopy
  pcopy() { printf '\033]52;c;%s\a' "$(base64 | tr -d '\n')"; }
  ```
- **tmux**: with `set -g set-clipboard on` in `~/.tmux.conf`, selections in copy mode are sent to the device over OSC 52. Inside tmux, use `tmux load-buffer -w -` (tmux 3.2+) instead of pcopy, e.g. `some-command | tmux load-buffer -w -`.
- **Neovim** 0.10+: use OSC 52 for copying only (reads are refused, so paste from Neovim's own register). In `init.lua`:
  ```lua
  local osc52 = require('vim.ui.clipboard.osc52')
  local function reg() return vim.split(vim.fn.getreg('"'), '\n') end
  vim.g.clipboard = { name = 'OSC 52', copy = { ['+'] = osc52.copy('+'), ['*'] = osc52.copy('*') },
                      paste = { ['+'] = reg, ['*'] = reg } }
  ```
  Then `"+y` copies to the device's clipboard.

## Reader (view)

- Supports `.txt`, `.md`, `.epub`, `.cbz` and pictures (`.jpg`/`.png`/`.webp`; paging moves to the previous/next picture in the same directory), stored on the microSD card (FAT32) or on a saved SSH host; `.pdf` works only from an SSH host (the host renders it).
  - `view`: a full-screen books screen: the recently read books first, then the books in the current directory (`/books` if you have not used `cd`, or the root if that does not exist). Tap one to read it (or use the arrows and Enter); folders open in place. Hold a recently read book (or press `d`) to take it off the list: the file and its reading position stay. `Aa` opens the layout settings, rotation included. Closing a book comes back to this screen; Close returns to the console.
  - `view comics/`: lists a directory on the terminal instead; `view 3` then opens the 3rd entry.
  - `view novel.txt`: looks in the current directory first, then for `/books/novel.txt` and `/novel.txt`.
  - `view myserver:~/Books/`: lists a directory on the host `myserver` (a name saved with `host add`; jump hosts work as usual); `view myserver:~/Books/a.epub` opens a book there.
- txt can be UTF-8, UTF-16 with a BOM, or GBK/GB18030 (detected automatically). Lines like "第一章……" or "第三回……" (Chinese chapter headings) are treated as chapter titles and start a new page; hard-wrapped English text such as Project Gutenberg books is reflowed.
- Markdown: headings, bold, lists (also task lists), quotes (GitHub's `> [!NOTE]` alerts too), code blocks and code spans, footnotes and tables are laid out; links show their text; front matter (`---` YAML at the top), HTML comments and images (badges included) are left out. A table narrow enough for a portrait page keeps its columns, aligned, in the code font; a wider one becomes one paragraph per row (`• first cell — Header: cell · ...`). EPUB is read in spine order, keeping paragraphs and headings; images are skipped.
- Emoji (`full`): drawn from Noto Emoji's black-and-white outlines at the text size, in every format the reader shows (txt, md, epub, HTML, web pages, book titles). Sequences are joined as on a phone: 👨‍💻, 🏳️‍🌈, flags (a small flag with the country code), keycaps 1️⃣; skin tones are drawn as the default one. Characters that are text by default (© ↔ ☺ ♥) stay text unless followed by U+FE0F. The data lives in its own flash partition; without it emoji are drawn as boxes.
- Fonts: efont for CJK, FreeSerif (proportional) for Latin text. 12 sizes from 16 to 44 pixels; line breaking follows Chinese punctuation rules, text is justified, and Chinese paragraphs are indented by two characters.
- CBZ: JPEG/PNG/WebP pages in natural file-name order (`p2` before `p10`), scaled to full screen, tone-mapped and dithered to 16 grays: a global contrast stretch mixed half and half with local contrast (CLAHE over tiles of about 128 px), so detail in shadows and bright skies stays visible while white paper stays white. The same applies to pictures, PDF pages, web pictures and the power-off cover. Remote CBZ pages are fetched one at a time with `unzip -p` on the host (without unzip the whole file is downloaded, up to 6 MB). Progressive JPEG is not supported. WebP: lossy and lossless, transparency is shown on white; animated WebP is not supported.
- PDF: the host needs poppler (`pdfinfo`, `pdftoppm`; `poppler-utils` on Debian, `brew install poppler` on macOS). The host renders each page to a grayscale PNG at the screen size and sends it over; while you read a page, the next one is prefetched in the background.
- Files are read into PSRAM in full; txt/md/epub are limited to 6 MB.

**Paging and gestures** (based on where the finger touches down)

| Action | Effect |
|---|---|
| Tap the left third | Previous page |
| Tap anywhere else | Next page |
| Tap the center or the top edge | Menu |
| Swipe left / up | Next page |
| Swipe right / down | Previous page |
| Pull down from the top edge | Menu |
| Hold for 0.6 s | Add / remove a bookmark (a folded corner appears at the top right) |

In the settings, taps can be changed to "all forward" or "right side = back" (left-handed). A tap released within 0.15 s of a page refresh is ignored, so one tap never turns two pages.

**Keys** (with the touch keyboard hidden, using a USB keyboard via `host/ptkeys.py`, or in builds with a hardware keyboard)

| Key | Effect |
|---|---|
| → ↓ PgDn Space Enter `n` `j` `l` | Next page |
| ← ↑ PgUp Backspace `p` `k` `h` | Previous page |
| Home / `g`, End / `G` | First page / last page |
| `]` `.` `>`, `[` `,` `<` | Next chapter / start of this chapter (again: previous chapter); 10 pages forward/back for comics and PDF |
| Number + Enter, number + `%` | Go to page N / to N percent |
| `t` or `c` | Table of contents |
| `b`, `B` | Add/remove bookmark, bookmark list |
| `+` / `-` | Font size |
| `s` | Layout settings |
| `m` or Tab | Menu |
| `o` | Recently read books |
| `r` | Flashing full refresh |
| `q` or Esc | Quit |

- **Menu** (bottom panel): title, current chapter, page number and percentage; a progress bar (tap to jump there; the small ticks mark chapter starts); buttons: previous chapter, contents, bookmark, bookmark list, next chapter, quit, recent books, `A-`/`A+`, `Aa` (layout settings), close. For pictures, CBZ and PDF: `Rotate` turns the screen by 90°.
- **Layout settings**: font size, line spacing (1.2–2.0×), left/right margins, flashing full refresh interval (every 1/3/5/10/15/20/30 pages or never), tap mode, rotation. Changing a setting re-lays out the page immediately; the settings apply to all books. Rotation turns the screen by 90° each step and keeps it there (as the keyboard's rotation lock does: `rotate auto` follows the device's position again); inside the reader the screen does not follow the device's position by itself.
- **Table of contents**: EPUB uses the book's own contents (EPUB 3 nav or EPUB 2 NCX); with fewer than 3 entries it falls back to headings and chapter lines from the text. txt uses the detected chapter lines, Markdown its headings.
- **Bookmarks** are stored in the chip's internal flash (LittleFS). For text books they record byte offsets, so they still point to the same passage after changing the font size or orientation. The **reading position** and the 12 most recent books are kept in NVS.
- **Layout and refresh**: the page at the current position is laid out at once; the page table is built in the background (done within a few seconds; until then the total page count is shown with a `~`). Text pages appear with a fast update and are redrawn in 16 grays after 2.5 s of quiet; a flashing full refresh at the configured interval removes ghosting.

## Browser (web)

- `web example.com`: opens an address (`https://` is used when no `http://` is given); `web e-paper how it works`: input that does not look like an address is searched with DuckDuckGo's no-JavaScript version; plain `web`: back to the last page.
- Pages are converted to plain text and shown in the reader: paging, font size, contents and the progress bar work as for books. Headings, paragraphs, lists, quotes and preformatted text are kept; each table row becomes a paragraph; images with alt text show as `[img: description]`.
- Link texts are followed by a number, e.g. `E-paper[12]`. To follow a link, type the number and press Enter (or press `f` first), tap the number `[12]`, or use the "Links" list in the menu.
- Encodings: UTF-8; GBK/GB2312/GB18030 and ISO-8859-1/Windows-1252 are converted automatically.
- Markdown (an address ending in `.md`, or a `text/markdown` page) is shown like a `.md` book, with numbered links; a file page on github.com (`.../blob/<branch>/README.md`) is fetched from raw.githubusercontent.com instead, so READMEs read well.
- Plain text is shown like txt; JPEG/PNG/WebP are shown full screen; for EPUB/PDF/CBZ/ZIP you are asked whether to save the file to the current directory on the microSD card, to open later with `view`.
- Certificates are not checked (the device has no CA certificates), at most 8 redirects are followed, and at most 2 MB is read per page. While loading, press `q`, Esc or Ctrl-C, or tap the screen, to stop. The back/forward history holds up to 40 pages.
- Not supported: JavaScript, cookies and logins, form submission (except search), images inside pages.

| Key | Effect |
|---|---|
| Number + Enter (or `f`, then the number) | Follow link N |
| Number + `%` | Go to N percent |
| Backspace / `h`, `l` | Back, forward |
| `u` | Enter a new address (treated as a search if it contains spaces) |
| `/` | New search |
| `r`, `R` | Reload, flashing full refresh |
| `L` or `o` | Link list |
| `q` | Quit the browser |

## Files, scp, command history

- Paths without a `host:` prefix are on the microSD card; relative paths start from the current directory (`cd`). The prompt shows the current directory, e.g. `pt:/books>`.
- `scp` runs `cat` over SSH (no sftp needed on the remote side) and works through jump hosts; remote paths starting with `~/` expand to the home directory. `scp -r` transfers directories as a tar stream (the remote side needs `tar`); macOS `._*` and `.DS_Store` files are not downloaded. Copies between two hosts pass through the device's memory (up to a few MB).
- `wget` downloads to the card (https without certificate checks); `curl` is the same command.
- `cp` with `host:path` on one side is the same as `scp`.
- **Command history** (zsh-like): stored on the card in `/.pt_history`; the last 300 entries are loaded at boot. ↑/↓ search by the prefix already typed, Ctrl-R searches incrementally, and `!!`, `!n`, `!-n`, `!prefix` repeat a command. Commands starting with a space, `wifi <ssid> <password>` lines and `lock` lines with an extra argument are not recorded (passwords asked for at a prompt are never part of the line); consecutive duplicates are stored once. Without a card (or in the lite build) history is kept only in memory and is lost on restart.

## Power button, power off and cover

- **Power saving** (automatic, in the console and the reader): one second after the last input, SSH output or screen update the CPU drops from 240 to 80 MHz and the main loop polls every 25 ms instead of every 1 ms; any touch or key brings full speed back at once. Without an SSH session and without input for 10 s, WiFi uses the deeper modem sleep (it wakes every few beacons). `status` shows the CPU clock and the share of time spent at 80 MHz.
- **Standby**: after 10 minutes without input (`standby <minutes>` changes it, `standby off` disables it, `standby now` enters it at once) WiFi is switched off and the chip goes into light sleep; the screen keeps what it showed and the status bar says `standby`. Touching the screen wakes it (that touch types nothing) and WiFi reconnects within a few seconds. The reader does the same while a book from the microSD card (or the books screen) is open: the page stays as it is and the waking touch does not turn it. No standby while an SSH session is open, another command or full-screen page (a book or web page read over the network, the pomodoro page, scp, ...) is running, the pomodoro timer is counting, a computer is connected over USB or the battery is charging. `status` shows what it detects on USB. A standby started with `standby now` while a computer is connected may drop the USB serial link until the cable is plugged in again.
- `poweroff` (or `shutdown`, `off`): shows the cover, then cuts the battery power. On USB power the board cannot switch off, so it goes into deep-sleep standby with the cover left on screen; press the power button to start again.
- **The power button switches on and off**: software cannot read the PaperS3's power button, and pressing it while running cuts power and resets the whole device. The firmware keeps a "running" mark in NVS; if the mark is still set at boot and the reset was a power-on reset, this is taken as a power button press: the cover is shown and the device switches off. Side effect: the first start after the battery ran flat first completes this "power off", so press the power button once more. `status` shows the reason for the last boot under "last boot".
- `cover <picture>` or `cover myserver:~/pic.jpg`: sets the power-off cover (JPEG/PNG/WebP, orientation chosen from the picture's shape). It is stored in the chip's flash (LittleFS), so no SD card is needed; plain `cover` previews what power-off will show (any key closes it) and then says where it comes from, `cover off` restores the default text card. The e-ink screen keeps the picture after power is cut.
- `cover auto myserver:~/cover.png`: at every `poweroff` the device reads the picture at that path on the saved host (over SSH, at most about 15 s) and uses it as the cover; if that fails, the previous cover stays. Keep the picture there up to date however you like. `cover auto off` stops it. The power button does the same (it takes a little longer, as WiFi has to reconnect first).
- While the [lock](#lock) is on, power off shows the **lock cover** instead and `cover auto` is skipped, so a locked device never shows the normal cover's content. `cover lock <picture>` or `cover lock myserver:~/pic.jpg` sets it (stored like the cover, in its own file), `cover lock show` previews it, `cover lock off` goes back to the default card. With the lock off, nothing changes. `cover` shows both.

## Pomodoro

```
pomo                 full-screen timer (pomodoro works too)
pomo status          state, today's count and the settings
pomo start [min]     start a work session (default 25 min; min: this session only)
pomo pause | resume
pomo skip            end the current phase now and go to the next
pomo stop
pomo set 25 5 15 4   work, break, long break (minutes), long break after every N sessions
pomo sound on|off    beep at the end of each phase (default on)
```

- The timer runs in the background, on the console, in an SSH session and behind the lock screen. The status bar shows the phase, minutes left and session, e.g. `work 24m 2/4`. When a phase ends, the next starts by itself: the buzzer beeps (3 high beeps when work ends, 2 lower ones when a break ends), the status bar box turns black for 20 seconds, and the console prints a line.
- `pomo`: big `mm:ss`, a progress bar, the end time and four touch buttons (Start/Pause/Resume, Skip, Stop, Close). Keys: space pauses or resumes, `s` skips, `x` stops, `q` or Esc closes; the timer keeps running after Close. The page flashes once when a phase changes.
- Finished work sessions are counted per day (by the clock; NVS). The timer itself is kept in RAM only: power off or standby stops it.

## Lock

A PIN or password keeps others out of the terminal. When the lock is on, the device asks for it at every start, before WiFi connects; the console and SSH are not available until it is entered. Pressing the power button on the lock screen still powers off (showing the lock cover).

```
lock                 state: on/off, PIN or password, wrong attempts, lockout time left
lock on              turn it on (sets a passcode first if there is none)
lock off             turn it off (asks for the passcode)
lock passcode        change the passcode (asks for the current one first)
lock clear           remove the passcode (lock off first; asks for it)
lock now             lock the screen now (the Lock key on the Fn page does the same)
```

- Two kinds of passcode: a **PIN** (4–16 digits) or a **password** (6–32 letters and digits, at least one letter). `lock on` and `lock passcode` ask for the kind, then the new passcode twice (enter it, then confirm it; if the two differ you are asked again, up to 3 times). Passcodes are never shown (one `*` per character), never typed on the command line and never stored in the command history.
- **PIN**: the lock screen is a large number pad (1–9, ⌫, 0, OK), in landscape and portrait. **Password**: a masked field above the touch keyboard. Keys from a computer over USB (`host/ptkeys.py`) work on both; Enter confirms, Backspace deletes.
- **Lock** on the touch keyboard's Fn page locks the screen at once; when the lock is off, it starts `lock on` in the console. An SSH session stays open behind the lock screen and continues after unlocking.
- **Wrong attempts**: 5 are free; then each wrong attempt locks the screen for 1 minute, then 5, then 15, then 60 minutes each. The lock screen shows the attempts left and a countdown. The count and the time left are kept in flash, so restarting or cutting the power does not reset them (the countdown only runs while the device is on). A correct passcode resets the count. Wrong attempts at `lock off` / `lock passcode` count too.
- Only a random salt and an iterated SHA-256 of the passcode are stored (in NVS), never the passcode itself.
- Forgot the passcode: erase the flash and reinstall (see [Installation](#installation)); this also clears WiFi, the device key and the host list.
- The lock keeps people out of the terminal, but the flash is not encrypted: someone with the device and a USB cable can still reflash it or read the stored settings.

## Building from source

```sh
pipx install platformio            # or pip install platformio
git clone https://github.com/Kymer0615/paper_terminal.git
cd paper_terminal
pio run -e full -t upload          # USB-C to the computer; the first run downloads the toolchain and libraries
pio run -e lite -t upload
pio run -e full -t mergebin        # dist/paper_terminal-full.bin: single image, written from 0x0
pio device monitor                 # USB serial (log, console mirror)
```

Pinned versions: espressif32 6.9.0 (Arduino-ESP32 2.0.x), M5Unified 0.2.29, M5GFX 0.3.0, LibSSH-ESP32 5.10.0. Partition tables: `full` uses `partitions_full.csv` (app 6.25 MB at 0x10000, `emoji` data 2 MB at 0x650000, spiffs 3.4 MB; no second app slot, as there are no OTA updates); `lite` keeps Arduino's `default_16MB.csv` (app 6.25 MB ×2, spiffs 3.4 MB). NVS, spiffs and coredump are at the same places in both, so switching keeps the settings. `pio run -e full -t upload` also writes `assets/emoji.bin` to the emoji partition (`tools/emoji_image.py`).

### Feature flags

Features are compile-time flags (`src/term/features.h`), set with `-D` in `platformio.ini`; `help` and Tab completion list only the commands that are compiled in.

| Flag | Contents | Depends on | full | lite |
|---|---|---|---|---|
| `PT_NETTOOLS` | `ping`, `nslookup`, `scp` (incl. `-r`), `wget` | downloads go to the microSD card (the card mount code is always present) | 1 | 0 |
| `PT_SDFILES` | `cd pwd ls cat cp mv rm mkdir df`; command history saved on the card | — | 1 | 0 |
| `PT_VIEW` | the `view` reader | — | 1 | 0 |
| `PT_WEB` | the `web` browser | needs `PT_VIEW` | 1 | 0 |
| `PT_SIXEL` | Sixel pictures (when off, DA1 no longer announces Sixel) | — | 1 | 1 |
| `PT_COVER` | custom power-off cover `cover` (`poweroff` and the default card are always present) | — | 1 | 0 |
| `PT_CLIPBOARD` | clipboard: touch selection, OSC 52, Paste key, `clip` | — | 1 | 1 |
| `PT_LOCK` | screen lock `lock`, the Lock key, `cover lock` (with `PT_COVER`) | — | 1 | 1 |
| `PT_POMODORO` | pomodoro timer `pomo` | — | 1 | 1 |
| `PT_FONTS_ALL` | 5 font sizes; 0 = only 12×24 and 16×32 | — | 1 | 0 |
| `PT_BBQ20KBD` | BBQ20KBD I2C keyboard (source files not in this repository, see below) | — | 0 | 0 |
| `PT_DEBUG` | developer commands `bench`, `mirror` | — | 0 | 0 |

The microSD mount (`sdcard.cpp`) and picture decoding (`picture.cpp`) are small shared modules without their own flags; the linker drops them when unused. The flags are independent of each other (except that `PT_WEB` needs `PT_VIEW`).

Custom builds: extend an environment in `platformio.ini` and change the flags, e.g. without the browser:

```ini
[env:noweb]
extends = env:full
build_unflags = -DPT_WEB=1
build_flags = ${env:full.build_flags} -DPT_WEB=0
```

Measured sizes (app partition 6,553,600 bytes):

| Combination | App size |
|---|---|
| `full` | 5,839,961 (89.1%) |
| `lite` | 4,396,269 (67.1%) |
| full without `PT_WEB` | 5,766,145 |
| full without `PT_VIEW` + `PT_WEB` | 5,597,549 |
| full without `PT_NETTOOLS` | 5,769,577 |
| full without `PT_SDFILES` | 5,786,605 |
| full without `PT_COVER` + `PT_CLIPBOARD` + `PT_SIXEL` | 5,784,893 |
| lite without `PT_SIXEL` + `PT_CLIPBOARD` | 4,350,417 |
| lite with `PT_SDFILES` + `PT_COVER` + `PT_DEBUG` | 4,448,193 |
| lite with `PT_VIEW` | 4,603,137 |

The big items are the fonts (the bitmaps for 5 sizes total about 2.1 MB; `PT_FONTS_ALL=0` saves about 1 MB), the efont CJK font, libssh/mbedTLS and WiFi.

### BBQ20KBD

The firmware originally also supported a BBQ20KBD keyboard on the HC1.25-4P port on the back (I2C: SDA = G2, SCL = G1). Its source files (`keyboard.*`, `keymap.*`, `keymap_default.h`) are not included in this repository; every related code path is inside `#if PT_BBQ20KBD`, so putting those files back and setting `-DPT_BBQ20KBD=1` restores it. With the flag off, the touch keyboard behaves exactly as with "no hardware keyboard attached", and the screen orientation follows only the IMU and the rotation lock.

### Regenerating the fonts

`src/term/font_*.cpp` are generated and committed; normally there is no need to regenerate them. After changing `tools/mkfont.py`:

```sh
pip install -r tools/requirements.txt
sh tools/fetch_fonts.sh                # download the fonts into fonts/ (not committed)
python3 tools/mkfont.py --all --preview /tmp/preview.png
```

`assets/emoji.bin` (the emoji partition's data) is generated and committed too; `python3 tools/mkemoji.py` rebuilds it from the Noto Emoji font and Unicode's `emoji-test.txt` that `fetch_fonts.sh` downloads (it also needs HarfBuzz's `hb-shape`, e.g. `brew install harfbuzz` or `apt install libharfbuzz-bin`).

Font sources and licenses are in [`fonts/LICENSES.md`](fonts/LICENSES.md): Fira Mono (Nerd Fonts version), DejaVu Sans Mono / DejaVu Sans, Noto Sans Symbols / Symbols 2 / Math, all freely redistributable. `rd_gbk.cpp` (the GBK table) is generated by `tools/mkgbk.py`.

For an overview of the code, see [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

## Known limitations and troubleshooting

- **No reaction after flashing / screen unchanged**: the chip is stuck in ROM download mode. Long-press the power button to switch off, unplug and replug USB, then short-press the power button to start.
- **First flash cannot connect**: with USB connected to the computer, hold the power button until the LED on the back blinks red (download mode), then flash.
- **Pressing the power button switches the device off first**: this is by design (see [Power button](#power-button-power-off-and-cover)); after the battery ran flat, the first start needs one more press.
- **`ssh` says the host key changed**: once you are sure the server really changed its key, run `forget host:port` and connect again.
- **The server rejects authentication**: check that the whole line from `pubkey` was added to `authorized_keys` (one line, not broken). Only public-key authentication is supported, no password login.
- **WiFi**: 2.4 GHz only. Personal (WPA/WPA2/WPA3 password) and WPA2-Enterprise networks with a username and password ([eduroam](#enterprise-wifi-eduroam)); no captive-portal (web login) networks. `wifi` shows the state, the saved networks and the last error, `scan` lists networks.
- **https certificates are not checked** (`wget`, `web`): the device has no CA certificate store, so use it for public content only, not for downloads whose integrity matters. SSH is not affected (host keys are checked).
- **Clock**: the time comes from NTP and is only available once WiFi is connected; the default is UTC, set the time zone with `tz` (see [Time zone](#time-zone)).
- **Ghosting**: Rfsh on the Fn page or `refresh` does a flashing full refresh; a longer frame period such as `epd 20` is cleaner but slower.
- **Display stutters**: USB serial prints UI loop iterations that take longer than 100 ms (`[slow ...]`). When a computer is connected over USB but nothing reads the serial port, the output is discarded and does not stall the device.
- Not supported: Mosh, SSH port forwarding, X11, password login, ssh-agent, several sessions at once.
- The reader does not support progressive JPEG, and EPUB images are not shown; the browser does not support JavaScript.
- Sixel inside tmux has not been tested.

## Developer tools

`host/` contains small tools that work over USB serial (`pip install -r host/requirements.txt`):

```sh
python3 host/ptkeys.py            # use the computer keyboard as the PaperS3's keyboard, Ctrl-] quits
python3 host/ptkeys.py --send "status"   # send one command line and print the output
python3 host/ptshot.py -o s.png   # capture the current screen (the frame buffer before the e-ink waveform)
```

On USB serial, input starting with a NUL byte is a developer hook: `\0S` takes a screenshot (used by `ptshot.py`), `\0T` + x(u16) + y(u16) + state(u8) simulates a touch; `PT_BBQ20KBD` builds also have `\0K` (simulated keyboard event) and `\0M` (keymap upload).

## License

The project's code: MIT (see [`LICENSE`](LICENSE); change it as needed). Third-party parts keep their own licenses, see [`THIRD_PARTY.md`](THIRD_PARTY.md): libvterm (MIT), the e-ink driver in `src/epd` (derived from M5GFX / LovyanGFX's Panel_EPD, FreeBSD), LibSSH-ESP32 (LGPL-2.1), M5Unified / M5GFX (MIT), efont (BSD-3-Clause), FreeSerif / FreeSans (GPLv3 + font exception), fonts (OFL 1.1 / Bitstream Vera), and others.
