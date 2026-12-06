# PlatformIO extra script: `pio run -e <env> -t mergebin` writes dist/paper_terminal-<env>.bin, one
# image to flash at offset 0 (web installer, M5Burner, `esptool.py write_flash 0x0 ...`).
#
# It runs `esptool.py --chip esp32s3 merge_bin` with exactly what `pio run -t upload` writes: the
# same images at the same offsets (bootloader 0x0, partition table 0x8000, boot_app0 0xe000,
# firmware 0x10000) and the same --flash_mode / --flash_freq / --flash_size, taken from the
# build environment rather than repeated here.
import os

Import("env")  # noqa: F821  (provided by PlatformIO)


def _opt(flags, name):
    return flags[flags.index(name) + 1]


def merge_bin(source, target, env):
    flags = [env.subst(f) for f in env["UPLOADERFLAGS"]]
    images = [(env.subst(off), env.subst(path)) for off, path in env["FLASH_EXTRA_IMAGES"]]
    images.append((env.subst("$ESP32_APP_OFFSET"), env.subst("$BUILD_DIR/${PROGNAME}.bin")))
    images.sort(key=lambda i: int(i[0], 16))
    out_dir = os.path.join(env.subst("$PROJECT_DIR"), "dist")
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, "paper_terminal-%s.bin" % env["PIOENV"])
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
    title="Merged image",
    description="Single image for offset 0 (dist/paper_terminal-<env>.bin)",
)
