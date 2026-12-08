# PlatformIO extra script (pre, full build): assets/emoji.bin goes to the "emoji" partition
# (partitions_full.csv) as one more flash image, so `pio run -t upload` writes it with the app and
# `-t mergebin` (tools/merge_bin.py) puts it into the single image and the web installer's parts.
import os

Import("env")  # noqa: F821  (provided by PlatformIO)

EMOJI_OFFSET = "0x650000"  # partitions_full.csv

env.Append(  # noqa: F821
    FLASH_EXTRA_IMAGES=[(EMOJI_OFFSET, os.path.join(env.subst("$PROJECT_DIR"), "assets", "emoji.bin"))]  # noqa: F821
)
