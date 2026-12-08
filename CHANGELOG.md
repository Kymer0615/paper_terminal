# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow [SemVer](https://semver.org/).

## Unreleased

- **New partition table for `full`** (`partitions_full.csv`): the unused second app slot (the firmware has no OTA updates) became an `emoji` data partition at 0x650000; app0, NVS, spiffs and coredump stay where they were, so settings, bookmarks and the cover are kept. Install this version once with the web installer (without erase) or the single image to get the new table; after that the app image at 0x10000 works as before, together with `paper_terminal-emoji.bin` at 0x650000 when the emoji data changes. With the old table the firmware still runs, only emoji are drawn as boxes (`status` tells). `lite` keeps the old table.
- Emoji in the reader (`full`): Noto Emoji's black-and-white outlines (from the emoji partition, `assets/emoji.bin`, made by `tools/mkemoji.py`) drawn with stb_truetype at the text size, in txt, Markdown, EPUB, HTML, web pages and book titles. ZWJ sequences, flags, keycaps and the emoji/text presentation selectors work as on a phone; skin tones are drawn as the default. Documents now keep the joiner, variation selector and tag characters, which used to be dropped.
- Markdown: tables are laid out as tables: aligned columns in the code font under a bold header and a rule when they fit a portrait page, otherwise one paragraph per row (`• first cell — Header: cell · ...`); a table no longer needs a leading `|`. Front matter at the top, HTML comments over several lines, badge images (`[![...](...)](...)`), strikethrough markers and nested-quote markers are left out (they used to show as text or turn into a rule and a heading); code spans are kept as written (no emphasis inside), footnotes show their text (`[1] ...`), reference links work, GitHub's `> [!NOTE]` alerts become a bold title, and a space before bold text no longer becomes part of it.
- Reader layout: wrapped lines of list items start under the item's text instead of under the bullet (also in EPUB and web pages); code blocks get a light gray band and space above and below them.
- Browser: Markdown pages (an address ending in `.md` served as text, or `text/markdown`) are shown as Markdown with numbered links instead of raw text; a github.com file page of a Markdown file is fetched from raw.githubusercontent.com.
- WiFi keeps every network joined (up to 20), not only the last one: at power-on the most recent is joined, and when it is not in range a scan picks the strongest saved one. `wifi` lists them, `wifi "<ssid>"` with Enter at the password prompt switches to a saved one, `wifi -d "<ssid>"` forgets one. The single saved network of earlier versions is carried over.
- `scan` found nothing while the device kept trying to join a saved network out of range (the driver refuses to scan then): it now stops that attempt for the scan and joins again afterwards.
- Power saving: one second after the last input, SSH output or screen update the CPU drops to 80 MHz and the main loop polls every 25 ms (it used to spin every 1 ms at 240 MHz, reading the touch controller each time); WiFi uses WIFI_PS_MAX_MODEM without an SSH session and input. `status` shows the clock and the share of time at 80 MHz.
- Standby (`standby [now | off | <minutes>]`, default 10 minutes): WiFi off and light sleep with the screen kept, woken by the touch controller's interrupt line; also in the reader with a book from the card (the page is kept, the waking touch does not turn it). Not with an SSH session, another running command or page, a counting pomodoro timer, a computer on USB or a charging battery.
- The reader's loops (pages, menus, contents, the books screen) save power like the console: 80 MHz and slower polling while idle, full speed as soon as a key or touch comes in.
- A jump host can be reached through a Cloudflare Tunnel (`host add desk user@10.147.17.5 via myserver`, where `myserver` is `via cloudflare`): the tunnel got its own bridge task, so the jump host's SSH session runs over the tunnel and the target's over the jump host's forwarded channel. To fit three encrypted layers in internal RAM, the tunnel task's stack went from 12 to 5 KB (it uses under 2 KB) and, while a connection is set up, libssh's allocations from 256 bytes go to PSRAM.
- Pictures (CBZ, pictures, PDF pages, web pictures, the cover) are tone-mapped by local contrast: CLAHE over tiles of about 128 px (clip limit 2), mixed half and half with the global contrast stretch before dithering.
- Books screen: hold a recently read book (or press `d`) to take it off the list (the file and its reading position stay). Its `Aa` button opens the layout settings.
- Rotation inside the reader: a Rotation row in the `Aa` layout settings (also on the books screen) and a `Rotate` button in the picture / CBZ / PDF menu; PDF pages are rendered again for the new size. It fixes the rotation as the keyboard's lock key does.
- Tab completion knows each command's arguments: keywords, saved networks (`wifi`), hosts (`ssh`, `host`), recently read books and earlier `view` arguments, card paths for file commands, and for other commands what was typed in that position before. It used to offer saved hosts and card paths for every command.
- Command history: `wifi <ssid>` lines are recorded now (only `wifi <ssid> <password>` is left out); before, every `wifi` line was.
- `wifi -e`: the CA certificate can be pasted as PEM text (ending with an empty line) instead of read from the card, and certificates that do not parse are refused. Pasted lines after an Enter are no longer lost by the console's line reader.
- Console arguments: an apostrophe inside a word was taken for an opening quote and dropped, so a pasted `wifi Bob's_WiFi` saved `Bobs_WiFi`. Quotes now group words only at the start of a word, and a quote never closed is kept as typed.
- Falling back to another saved network never happened: the library calls an async scan failed after 6 s, and the scan takes a little longer while the driver is busy joining. The result is now awaited (up to 15 s), and the library's own reconnect is paused during the scan so it cannot abort it.
- Touch keyboard: Enter (and Backspace, Esc) did nothing while Shift was on, e.g. locked for capitals: libvterm sent them as CSI-u sequences, which neither the console nor shells read. They are now sent as plain characters.
- Plain `view` opens a full-screen books screen (recently read, then the books on the card; closing a book comes back to it); plain `pomo` opens the timer page (the text summary is `pomo status`); plain `cover` previews the cover before describing it. `view <dir>/` still lists on the terminal; `pomo show` and `cover show` still work.

- mbedTLS allocations of 4 KB and more (TLS record buffers) now come from PSRAM: the framework build puts them all in internal RAM, which left an SSH session inside a TLS tunnel without the internal block the AES hardware needs (`esp-aes: Failed to allocate memory`). Small allocations stay internal.
- SSH through a Cloudflare Tunnel without cloudflared: `host add <name> user@<hostname> via cloudflare` (and `ssh user@host via cloudflare`) opens a WebSocket to `https://<hostname>` and runs SSH inside it, like `cloudflared access ssh`. `host token <name>` stores a Cloudflare Access service token for hostnames behind Access. Works for `ssh`, `scp`, `view` and `cover auto`; not combined with a jump host yet.
- Touch keyboard: the `@` key on the 123 page typed nothing (its action "@" was taken for one of the keyboard's own "@NAME" functions).
- WPA2-Enterprise WiFi (eduroam and the like): `wifi -e <ssid> [pap]` asks for the username, password, outer identity and a CA certificate on the microSD card (PEM or DER, stored with the settings). PEAP and TTLS with MSCHAPv2, or TTLS-PAP; without a CA the server is not checked and the command warns. `wifi` and joining now report the last error (wrong password, network not found, 802.1X refused, ...); `scan` marks enterprise networks.
- Web installer page: Chinese or English by the browser's language, with a switch at the top right (remembered); the install buttons, notes and command-line instructions exist in both languages.
- Updates keep the settings: the web installer now writes the bootloader, partition table, boot_app0 and app separately instead of the merged image, whose 0xFF padding overwrote the NVS partition (WiFi, device key, hosts, known host keys, lock, other settings) on every install. Releases add `paper_terminal-<variant>-app.bin` for updates with esptool at 0x10000; the merged image (and M5Burner) is for first installs, and the docs now say that it clears the settings.
- E-ink ghosting under screens that never go quiet (nvitop, htop, a clock in byobu's status line): the 16-gray redraw that clears ghosting used to wait for 2.5 s without any screen update, so the touch keyboard's ghost stayed. It now also runs once no key or touch came for 2.5 s and an area has waited 6 s, in a gap between updates.
- WebP pictures (lossy, lossless, transparency on white) in `view`, CBZ pages, `web` and `cover`, via the libwebp 1.4.0 decoder (`lib/libwebp`, about 100 KB of flash). Animated WebP is not supported.
- `view <picture>` on the microSD card now pages through the other pictures in the same directory again (the directory was opened with a trailing slash and listed nothing).
- Pomodoro timer (`PT_POMODORO`, on in both builds): `pomo start|pause|resume|skip|stop|show|set|sound`. Runs in the background (console, SSH, lock screen), shown in the status bar, beeps and inverts the bar at each phase change; `pomo show` is a full-screen timer with touch buttons; sessions finished per day are counted.
- Setting a passcode asks for it again to confirm (a mismatch asks for both again, up to 3 times); `lock clear` removes the passcode.
- Screen lock (`PT_LOCK`, on in both builds): `lock on|off|now|passcode|clear` with a PIN (4-16 digits, full-screen number pad) or a password (6-32 letters and digits, masked field above the touch keyboard). Asked for at every start before WiFi connects; Lock key on the Fn page; 5 free wrong attempts, then lockouts of 1, 5, 15 and 60 minutes that survive restarts and power cuts. Only a salted, iterated SHA-256 is stored.
- `cover lock <picture> | show | off`: the power-off cover while the lock is on (`cover auto` is skipped then).
- Fn page: every key on the third row is now 2 units wide to make room for Lock.
- `cover auto <host>:<path>`: fetch the cover picture from a saved host at every poweroff (keeps the previous one on failure).
- Status bar at the top (time, SSH host, WiFi signal, battery with charging mark); `statusbar on|off`.
- Interactive `tz`: search ~80 built-in zones by city/country/zone name (English and Chinese), pick from a list, or `tz detect` by IP; new `date` command.
- README now in English (`README.md`) and Chinese (`README.zh-CN.md`).

## [0.1.0] - 2026-12-06

First public release.

### Terminal
- Standalone SSH client for the M5Stack PaperS3: WiFi, ed25519 device key (`keygen`, `pubkey`
  with QR code), saved hosts with optional jump host (`host add ... via ...`), trust-on-first-use
  host keys (`known`, `forget`), `~.` to disconnect.
- xterm-256color terminal on libvterm: alternate screen, mouse reporting, bracketed paste,
  256-line local scrollback, reflow on resize.
- E-ink rendering: 1-bit fast updates (~30 ms per keystroke) followed by a 16-gray clean-up;
  anti-aliased cell fonts in 8x16 / 10x20 / 12x24 / 14x28 / 16x32 with box drawing, Powerline,
  braille and symbols; CJK from efont.
- On-screen touch keyboard (letters, symbols, Fn page with F1-F12, navigation keys, font size,
  rotation lock, refresh, paste); sticky and lockable modifiers; key repeat.
- Automatic portrait / landscape from the IMU, or a locked rotation.
- Sixel graphics (yazi, chafa, img2sixel, timg), DA1 / XTVERSION / pixel-size replies.
- Clipboard: touch selection, OSC 52 from the host, Paste key, `clip`.
- Terminal bell on the buzzer; `epd` frame period setting; `tz` time zone setting.

### Tools (full build)
- Reader `view`: txt (UTF-8 / UTF-16 / GBK), Markdown, EPUB, CBZ and pictures from the microSD
  card or an SSH host, PDF rendered by the host; bookmarks, table of contents, reading positions,
  layout settings.
- Text web browser `web` with numbered links and DuckDuckGo search.
- `ping`, `nslookup`, `scp` (also `-r` and host-to-host), `wget`.
- microSD commands `cd pwd ls cat cp mv rm mkdir df`, Tab completion, zsh-like history saved on
  the card.
- `poweroff` with a custom cover picture (`cover`); the power button powers off the same way.

### Build and install
- Compile-time feature flags (`src/term/features.h`) and two PlatformIO environments, `full` and
  `lite`.
- Merged single images (`pio run -t mergebin`), GitHub Actions builds and releases, a browser
  installer (ESP Web Tools) on GitHub Pages, M5Burner instructions.
- Cell fonts regenerated from redistributable fonts only (Fira Mono Nerd Font, DejaVu, Noto Sans
  Symbols / Symbols 2 / Math).
