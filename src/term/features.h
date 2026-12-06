// Compile-time feature switches. platformio.ini sets them per environment (-D PT_xxx=0/1); a
// flag that is not set at all takes the default below, which is the full build.
//
//   PT_NETTOOLS   ping, nslookup, wget, scp (also scp -r)
//   PT_SDFILES    cd / pwd / ls / cat / cp / mv / rm / mkdir / df on the microSD card, and the
//                 command history saved on the card (without it the history lasts until reboot)
//   PT_VIEW       the reader: txt / md / epub / cbz / pictures from the card or a host, pdf from a host
//   PT_WEB        the text web browser (needs PT_VIEW: pages are shown by the reader)
//   PT_SIXEL      Sixel images in the terminal (and announcing them in DA1)
//   PT_COVER      custom power-off cover picture (poweroff itself, with the default card, is
//                 always there)
//   PT_CLIPBOARD  clipboard: touch selection, OSC 52 from the host, Paste key, "clip"
//   PT_LOCK       screen lock: PIN or password at boot and on "lock now" / the Fn page's Lock key,
//                 lockouts after wrong attempts, a separate power-off cover while locked
//   PT_POMODORO   pomodoro timer: runs in the background (also during SSH), shown in the status bar,
//                 beeps at the end of each phase; "pomo show" is a full-screen timer
//   PT_FONTS_ALL  all five cell sizes (8x16 10x20 12x24 14x28 16x32); 0 = only 12x24 and 16x32
//   PT_BBQ20KBD   BBQ20KBD I2C keyboard (keyboard.cpp / keymap.cpp, not part of this repository)
//   PT_DEBUG      developer commands (bench, mirror)
//
// Shared pieces need no flag of their own: the microSD mount (sdcard.cpp) and the picture decoder
// (picture.cpp) are compiled always and dropped by the linker when nothing uses them.
#pragma once

#ifndef PT_NETTOOLS
#define PT_NETTOOLS 1
#endif
#ifndef PT_SDFILES
#define PT_SDFILES 1
#endif
#ifndef PT_VIEW
#define PT_VIEW 1
#endif
#ifndef PT_WEB
#define PT_WEB PT_VIEW
#endif
#ifndef PT_SIXEL
#define PT_SIXEL 1
#endif
#ifndef PT_COVER
#define PT_COVER 1
#endif
#ifndef PT_CLIPBOARD
#define PT_CLIPBOARD 1
#endif
#ifndef PT_LOCK
#define PT_LOCK 1
#endif
#ifndef PT_POMODORO
#define PT_POMODORO 1
#endif
#ifndef PT_FONTS_ALL
#define PT_FONTS_ALL 1
#endif
#ifndef PT_BBQ20KBD
#define PT_BBQ20KBD 0
#endif
#ifndef PT_DEBUG
#define PT_DEBUG 0
#endif

#if PT_WEB && !PT_VIEW
#error "PT_WEB=1 needs PT_VIEW=1 (web pages are shown by the reader)"
#endif

// Anything that takes a path on the microSD card (Tab completes those).
#define PT_SD_PATHS (PT_SDFILES || PT_NETTOOLS || PT_VIEW || PT_COVER)
