# Architecture

A short map of the firmware (`src/`). The code comments explain the details and, mostly, why.

```
               USB serial ─┐            ┌──────────── console (console*.cpp, net_tools, sd_files, web)
 touch panel ─ TouchKeyboard ─ libvterm ┤ keys          │ local commands when no session is open
  (touchkbd)     keyboard encoder        └──── SshClient ─ sshio task ─ libssh ─ WiFi
                                                   │ stream buffers (PSRAM)
                         host output ── Vt (vt.cpp, libvterm screen) ── View (view.cpp)
                                          Sixel (sixel.cpp)              │ 8-bit gray canvas
                                                                         ▼
                                       PaperEPD (src/epd) ── epd task ── e-ink panel
```

## Tasks

* **ui** (`main.cpp`, core 1, 48 KB stack in internal RAM): reads every input, feeds the SSH
  session or the local console, renders damaged cells and pushes them to the panel. libssh's key
  exchange runs on this task during `ssh` / `scp` connects, hence the deep stack.
* **sshio** (`ssh.cpp`): once a shell is open it owns the libssh session. The UI only talks to it
  through two FreeRTOS stream buffers, so a slow network or a jump host never blocks typing or
  drawing. **sshjump** bridges the jump host's channel to a local socket when `via` is used;
  **sshcf** does the same for a Cloudflare Tunnel (`via cloudflare`): a TLS connection to
  `https://<host>` upgraded to a WebSocket, whose binary messages carry the SSH stream (the
  protocol of `cloudflared access ssh`, with an optional Access service token in the request).
* **epd** (`src/epd/paper_epd.cpp`): drives the waveform frames, at a higher priority than the
  SSH task so frames are not interrupted.

## Display pipeline

1. `Vt` (`vt.cpp`) wraps libvterm (`src/term/vterm/`, slightly patched). Damage callbacks mark
   cell ranges; `render()` draws only those, maps colours to grays so text stays readable in the
   1-bit waveform, keeps a 256-line scrollback in PSRAM, and handles Sixel (DCS q), OSC 52 and the
   pixel-size queries yazi & co. use.
2. `View` (`view.cpp`) draws cells into an 8-bit gray canvas in the current orientation, from the
   generated cell fonts (`font_*.cpp`, 4-bit anti-aliased) or, for CJK, from M5GFX's efont through
   a 512-glyph PSRAM cache (an efont lookup costs ~30 ms). Rotated orientations are turned back
   into the panel's native landscape in software.
3. Refresh policy: every change goes out at once in the 1-bit "fastest" waveform (~30 ms per
   keystroke); after ~1.2 s of quiet, areas that contain gray or have collected many fast updates
   are redrawn once in the 16-gray "text" waveform. `refresh` / Fn → Rfsh does a flashing clean
   redraw.
4. `PaperEPD` is a reworked copy of M5GFX's `Panel_EPD`: it adopts the bus M5Unified set up, skips
   idle rows and keeps a fixed frame period (`epd` command) so partial updates finish cleanly.

## Input

* `TouchKeyboard` (`touchkbd.cpp`): three pages of keys at the bottom of the screen; keys go
  through libvterm's keyboard encoder, so they produce exactly what xterm would send. Drags on
  the terminal scroll (mouse wheel for apps that asked for the mouse, arrow keys on the alternate
  screen, local scrollback otherwise); a long press selects text for the clipboard.
* USB serial: plain bytes are keys (`host/ptkeys.py`); a NUL starts a developer hook
  (`\0S` screenshot for `host/ptshot.py`, `\0T` simulated touch, and with `PT_BBQ20KBD` `\0K`/`\0M`).
* With `PT_BBQ20KBD` the I2C keyboard is polled too, and the touch keyboard hides while it is
  plugged in (those files are not in this repository).
* The IMU picks one of four orientations unless the rotation is locked.

## Console

`console.cpp` is the local shell: a line editor (UTF-8 aware, wrapping), zsh-like history (saved
on the microSD card with `PT_SDFILES`), Tab completion of commands, host names and card paths, and
the core commands (wifi, keygen/pubkey, hosts, ssh, font, rotate, ...). Optional tools live in
`net_tools.cpp` (ping, nslookup, scp incl. `-r` as a tar stream over an exec channel, wget),
`sd_files.cpp` (cd, ls, cp, ...), `console_tools.cpp` (shared helpers, power off, cover) and
`web.cpp`. `features.h` lists the build flags; `help`, Tab completion and the command dispatcher
use the same flags.

`lock.cpp` (`PT_LOCK`) is the screen lock: the passcode check (salted, iterated SHA-256 in NVS,
attempt counter and lockout countdown that survive restarts), the lock screen (a full-screen PIN
keypad read straight from the touch panel, or a masked field above the touch keyboard) and the
`lock` command. While it is up, `main.cpp` runs only the lock screen's loop: the terminal is not
drawn and no keys reach the console or the SSH session. At boot it comes before WiFi.

`pomodoro.cpp` (`PT_POMODORO`) is a millis()-based timer. `pomo::tick()` runs on every pass of
the UI loop, the lock screen's loop and the full-screen `pomo show` page. It plays the beeps and
moves on to the next phase. The status bar puts `pomo::bar_text()` into its redraw signature, so
it redraws once a minute. The console prints `pomo::take_message()` when no session is open.

Persistent settings (WiFi, device key, hosts, known host keys, font, rotation, reader settings)
are in NVS (`store.cpp`). Bookmarks and the cover pictures (`/cover.bin`, `/cover_lock.bin`) are
files on LittleFS in the `spiffs` partition.

`wifi_join.cpp` joins the saved network at boot, after `wifi` and before the cover update: a
personal network with `WiFi.begin(ssid, password)`, or WPA2-Enterprise through the IDF supplicant
(`esp_wifi_sta_wpa2_ent_*`: outer identity, username, password, TTLS inner method, CA as PEM).
The supplicant keeps a pointer to the CA rather than a copy, so the PEM text lives in a static
`String`, and its length passed includes the terminating NUL (mbedtls reads PEM only that way).
Reconnects after a drop are left to the Arduino WiFi library, which reuses that configuration.

## Reader and browser (`PT_VIEW`, `PT_WEB`)

* `rd_doc.cpp` turns txt (UTF-8 / UTF-16 / GBK), Markdown, HTML and EPUB (via `rd_zip.cpp`) into
  one flat document: a paragraph per line with a few marker bytes. Reading positions are byte
  offsets into it, so they survive font size and orientation changes.
* `rd_layout.cpp` lays it out: proportional Latin (FreeSerif) and the cell fonts' symbols, CJK
  from efont, CJK line-breaking rules, justification. Any page can be drawn from an offset at
  once; the page table is built in the background.
* `rd_emoji.cpp` (full build) finds emoji sequences in the text for the layout (longest match in
  a sorted table) and draws them with stb_truetype (`lib/stb_truetype`) from the `emoji` flash
  partition, which holds `assets/emoji.bin` (`tools/mkemoji.py`: a Noto Emoji subset and the
  sequence table) and is memory-mapped on first use.
* `reader.cpp` is the full-screen viewer: gestures, menu, table of contents, bookmarks, settings,
  CBZ / picture paging (`picture.cpp` decodes and dithers JPEG / PNG, and WebP through `lib/libwebp`), and PDF pages rendered by
  the SSH host with `pdftoppm` and prefetched.
* `web.cpp` fetches pages with HTTPClient, `rd_web.cpp` converts HTML to the reader's document
  format with numbered links, and the reader shows them.

## Power

The PaperS3's power button cannot be read; pressed while running it cuts the power. An NVS
"running" mark turns the next power-on reset into "power off": draw the cover, then cut the
battery (or deep-sleep on USB power). See the comment above `setup()` in `main.cpp`.
