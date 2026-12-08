#!/bin/sh
# Downloads the fonts tools/mkfont.py renders the terminal's cell fonts from into fonts/ (not
# committed: fonts/* is in .gitignore; licences are listed in fonts/LICENSES.md).
#
#   sh tools/fetch_fonts.sh
#   python3 tools/mkfont.py --all
#   python3 tools/mkemoji.py          (assets/emoji.bin; also needs HarfBuzz's hb-shape)
#
# Every font here may be redistributed (SIL OFL 1.1, or the Bitstream Vera / DejaVu licence).
# Versions are pinned so the generated font_*.cpp files can be reproduced.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR="$ROOT/fonts"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$DIR"

NERD_VERSION=v3.2.1
DEJAVU_VERSION=2.37
# notofonts.github.io commit (the Noto symbol fonts' published builds)
NOTO_COMMIT=bfc31afe577504bc57290a92d067747a4331e3a3
NOTO="https://raw.githubusercontent.com/notofonts/notofonts.github.io/$NOTO_COMMIT/fonts"

fetch() {  # url file
  echo "  $2"
  curl -fsSL --retry 3 --retry-all-errors -o "$2" "$1"
}

echo "Fira Mono Nerd Font $NERD_VERSION"
fetch "https://github.com/ryanoasis/nerd-fonts/releases/download/$NERD_VERSION/FiraMono.zip" "$TMP/FiraMono.zip"
unzip -o -q -j "$TMP/FiraMono.zip" FiraMonoNerdFont-Regular.otf LICENSE -d "$TMP/nerd"
cp "$TMP/nerd/FiraMonoNerdFont-Regular.otf" "$DIR/"
cp "$TMP/nerd/LICENSE" "$DIR/LICENSE-FiraMono-NerdFonts.txt"

echo "DejaVu Sans Mono, DejaVu Sans $DEJAVU_VERSION"
fetch "https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_$(echo "$DEJAVU_VERSION" | tr . _)/dejavu-fonts-ttf-${DEJAVU_VERSION}.tar.bz2" "$TMP/dejavu.tar.bz2"
tar -xjf "$TMP/dejavu.tar.bz2" -C "$TMP"
cp "$TMP/dejavu-fonts-ttf-${DEJAVU_VERSION}/ttf/DejaVuSansMono.ttf" "$DIR/"
cp "$TMP/dejavu-fonts-ttf-${DEJAVU_VERSION}/ttf/DejaVuSans.ttf" "$DIR/"
cp "$TMP/dejavu-fonts-ttf-${DEJAVU_VERSION}/LICENSE" "$DIR/LICENSE-DejaVu.txt"

echo "Noto Sans Math / Symbols 2 / Symbols"
fetch "$NOTO/NotoSansMath/hinted/ttf/NotoSansMath-Regular.ttf" "$DIR/NotoSansMath-Regular.ttf"
fetch "$NOTO/NotoSansSymbols2/hinted/ttf/NotoSansSymbols2-Regular.ttf" "$DIR/NotoSansSymbols2-Regular.ttf"
fetch "$NOTO/NotoSansSymbols/hinted/ttf/NotoSansSymbols-Regular.ttf" "$DIR/NotoSansSymbols-Regular.ttf"
fetch "https://raw.githubusercontent.com/notofonts/symbols/main/OFL.txt" "$DIR/LICENSE-Noto-OFL.txt"

# tools/mkemoji.py: Noto Emoji 3.002 (google/fonts commit) and Unicode's emoji sequence list.
GFONTS_COMMIT=b979dba422e445492b0eb9951ac52ee0b4d648c3
EMOJI_VERSION=15.1
echo "Noto Emoji (google/fonts @ ${GFONTS_COMMIT%${GFONTS_COMMIT#???????}}), emoji-test.txt $EMOJI_VERSION"
fetch "https://raw.githubusercontent.com/google/fonts/$GFONTS_COMMIT/ofl/notoemoji/NotoEmoji%5Bwght%5D.ttf" "$DIR/NotoEmoji[wght].ttf"
fetch "https://raw.githubusercontent.com/google/fonts/$GFONTS_COMMIT/ofl/notoemoji/OFL.txt" "$DIR/LICENSE-NotoEmoji-OFL.txt"
fetch "https://unicode.org/Public/emoji/$EMOJI_VERSION/emoji-test.txt" "$DIR/emoji-test.txt"

echo "done: $DIR"
