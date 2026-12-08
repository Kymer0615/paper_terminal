# Publishing to M5Burner

[M5Burner](https://docs.m5stack.com/en/download) is M5Stack's desktop flashing tool. Its firmware
list includes community uploads, so PaperS3 owners can install PaperTerminal without a toolchain
or a browser with Web Serial. M5Burner flashes one image at offset 0, which is exactly what the
release assets `paper_terminal-full.bin` / `paper_terminal-lite.bin` are.

> **The single image clears the settings.** Between the partition table and boot_app0 it holds
> 0xFF over the NVS partition (0x9000-0xdfff), where WiFi, the device key, saved hosts, known host
> keys, the lock and the other settings live, so every M5Burner flash resets them (the cover and
> bookmarks, on LittleFS, stay). Say so in the description: M5Burner for the first install; for
> updates, the web installer (it writes the parts separately) or
> `esptool.py --chip esp32s3 write_flash 0x10000 paper_terminal-full-app.bin 0x650000 paper_terminal-emoji.bin`
> (the full image also contains the emoji data at 0x650000).

> M5Burner's interface changes between versions and I could not check every screen. Steps marked
> **(unverified)** describe what to look for rather than exact labels; please correct this file
> after the first upload.

## What you need

* An M5Stack account (free; the same account as the M5Stack forum / shop / UIFlow). Create one at
  <https://uiflow2.m5stack.com/> or from M5Burner's login dialog.
* The current M5Burner for your OS from <https://docs.m5stack.com/en/download>.
* The merged images from the GitHub release (`paper_terminal-full.bin`, optionally
  `paper_terminal-lite.bin`), or built locally with `pio run -e full -t mergebin`
  (`dist/paper_terminal-full.bin`).
* Optional: a cover picture for the list entry, e.g. `docs/images/console.png`.

## Steps

1. Start M5Burner and **log in** (account / avatar button, usually at the top left or in the
   sidebar).
2. Open the **user center** (click the avatar / your user name after logging in). It lists the
   firmware you have uploaded.
3. Choose **Share** / **Upload firmware** / **Add** (the label differs by version
   **(unverified)**).
4. Fill in the form:
   * **Name**: `PaperTerminal` (upload `lite` as a second entry, `PaperTerminal Lite`, or as a
     second file of the same entry if the form allows several versions **(unverified)**).
   * **Device / category**: **PaperS3**. If PaperS3 is not in the list, check for an "M5Paper S3"
     or "ESP32-S3" entry and say so in the description; do not pick M5Paper (the older ESP32
     model): the image does not run there.
   * **Version**: the release tag without the `v`, e.g. `0.1.0`.
   * **Firmware file**: `paper_terminal-full.bin`.
   * **Cover / picture**: optional, `docs/images/console.png`.
   * **Description**: paste the text below.
5. Flash settings, if the form asks (otherwise M5Burner uses its defaults, which work for a merged
   image):
   * offset / address **0x0** (the image already contains the bootloader at 0x0, the partition
     table at 0x8000, boot_app0 at 0xe000 and the app at 0x10000);
   * chip ESP32-S3, flash size 16 MB, flash mode DIO, flash frequency 80 MHz;
   * baud rate 921600 or 1500000 (lower it to 460800 if flashing fails);
   * erase before flashing: on is fine for a first install. Off does not keep the settings
     either: the image itself overwrites the NVS partition (see the note at the top).
6. Submit. Depending on the version, the upload is either
   * **private**: M5Burner shows a share code / key; others enter it under "Share code" /
     "Import" to see the firmware **(unverified)**; or
   * **public after review** by M5Stack, after which it appears under the PaperS3 category for
     everyone **(unverified: review times are not documented)**.
7. Test the published entry yourself: select it in M5Burner, Download, Burn, then power-cycle
   (see below).
8. For each new release, edit the entry (or add a version) and upload the new `.bin`.

## Description to paste

```
PaperTerminal - a standalone SSH terminal for the M5Stack PaperS3 (no computer or Raspberry Pi
needed). WiFi + SSH (ed25519 device key, jump hosts, trust-on-first-use host keys), xterm-256color
via libvterm, on-screen touch keyboard, automatic portrait/landscape, Sixel images (yazi, chafa),
OSC 52 clipboard. The full build adds an e-book reader (txt/md/epub/cbz/pictures, PDF rendered by
the SSH host), a text web browser, ping/scp/wget and microSD file commands.

After flashing: if the screen stays unchanged, long-press the power button to switch off, unplug
and replug USB, then short-press to start. Then type: wifi "<ssid>", keygen, pubkey,
host add myserver user@example.com, ssh myserver.

Flashing this image resets the settings (WiFi, device key, hosts). To update and keep them, use
the web installer at https://kymer0615.github.io/paper_terminal/ instead.

Manual, source and licences: https://github.com/Kymer0615/paper_terminal
```

(For the lite entry, replace the second paragraph's first sentence with: "This is the lite build:
SSH terminal, touch keyboard, Sixel, clipboard; no reader, browser or file tools.")

## After flashing with M5Burner

The PaperS3 often stays in ROM download mode after any flashing tool finishes. Long-press the
power button until the device is off, unplug and replug the USB cable, then short-press the power
button. The first flash over a factory firmware may also need download mode to be entered by hand:
with USB connected, hold the power button until the LED on the back blinks red, then start
burning.

## Open questions

* Whether the upload form needs a specific file name or accepts several files per entry.
* Whether community firmware for PaperS3 is reviewed before it is listed, and how long that takes.
* Whether M5Burner lets the uploader set the flash offset, or always flashes at 0x0 (0x0 is right
  for these images either way).
