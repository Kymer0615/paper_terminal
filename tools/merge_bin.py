# PlatformIO extra script: `pio run -e <env> -t mergebin` writes, under dist/:
#
#   paper_terminal-<env>.bin      one image to flash at offset 0 (M5Burner, a first install with
#                                 `esptool.py write_flash 0x0 ...`). Between the partition table and
#                                 boot_app0 it holds 0xFF over the NVS partition (0x9000-0xdfff), so
#                                 flashing it clears the settings: WiFi, device key, hosts, ...
#   paper_terminal-<env>-app.bin  the application alone, for updates at 0x10000 (settings kept)
#   paper_terminal-emoji.bin      (full) the emoji partition's data, for 0x650000 (tools/emoji_image.py)
#   <env>/bootloader.bin, <env>/partitions.bin, <env>/boot_app0.bin, <env>/firmware.bin
#                                 the separate parts, which the web installer writes one by one
#                                 (NVS is not touched, so an update keeps the settings), and
#   <env>/manifest-parts.json     their offsets as ESP Web Tools "parts" (the workflow puts them
#                                 into docs/manifest-<env>.json).
#
# The images, offsets and --flash_mode / --flash_freq / --flash_size are exactly what
# `pio run -t upload` writes (bootloader 0x0, partition table 0x8000, boot_app0 0xe000, firmware
# 0x10000, for full also emoji.bin 0x650000), taken from the build environment rather than
# repeated here.
import json
import os
import shutil

Import("env")  # noqa: F821  (provided by PlatformIO)

# The name each part gets in dist/<env>/, by offset (anything else keeps its own file name).
PART_NAMES = {0x0: "bootloader.bin", 0x8000: "partitions.bin", 0xE000: "boot_app0.bin"}


def _opt(flags, name):
    return flags[flags.index(name) + 1]


def merge_bin(source, target, env):
    flags = [env.subst(f) for f in env["UPLOADERFLAGS"]]
    images = [(env.subst(off), env.subst(path)) for off, path in env["FLASH_EXTRA_IMAGES"]]
    app_off = env.subst("$ESP32_APP_OFFSET")
    app = env.subst("$BUILD_DIR/${PROGNAME}.bin")
    images.append((app_off, app))
    images.sort(key=lambda i: int(i[0], 16))
    name = env["PIOENV"]
    out_dir = os.path.join(env.subst("$PROJECT_DIR"), "dist")
    parts_dir = os.path.join(out_dir, name)
    os.makedirs(parts_dir, exist_ok=True)

    # The separate parts + their manifest entries.
    parts = []
    for off, path in images:
        o = int(off, 16)
        part = "firmware.bin" if path == app else PART_NAMES.get(o, os.path.basename(path))
        shutil.copyfile(path, os.path.join(parts_dir, part))
        parts.append({"path": "firmware/%s/%s" % (name, part), "offset": o})
        if path != app and o not in PART_NAMES:  # data images (emoji.bin) also on their own
            shutil.copyfile(path, os.path.join(out_dir, "paper_terminal-%s" % part))
    with open(os.path.join(parts_dir, "manifest-parts.json"), "w") as f:
        json.dump(parts, f, indent=2)
        f.write("\n")
    shutil.copyfile(app, os.path.join(out_dir, "paper_terminal-%s-app.bin" % name))
    print("parts: " + ", ".join("0x%x %s" % (p["offset"], p["path"]) for p in parts))

    # The single image for offset 0.
    out = os.path.join(out_dir, "paper_terminal-%s.bin" % name)
    cmd = ['"$PYTHONEXE"', '"$OBJCOPY"', "--chip", _opt(flags, "--chip"), "merge_bin", "-o", '"%s"' % out,
           "--flash_mode", _opt(flags, "--flash_mode"), "--flash_freq", _opt(flags, "--flash_freq"),
           "--flash_size", _opt(flags, "--flash_size")]
    for off, path in images:
        cmd += [off, '"%s"' % path]
    print("merge_bin: " + " ".join(env.subst(c) for c in cmd))
    return env.Execute(" ".join(cmd))


env.AddCustomTarget(  # noqa: F821
    name="mergebin",
    dependencies="$BUILD_DIR/${PROGNAME}.bin",
    actions=merge_bin,
    title="Merged image and parts",
    description="dist/paper_terminal-<env>.bin (offset 0), -app.bin (0x10000), dist/<env>/ (web installer)",
)
