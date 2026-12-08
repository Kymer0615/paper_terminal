# Web installer (GitHub Pages)

`docs/` is the browser installer: `index.html` uses [ESP Web Tools](https://esphome.github.io/esp-web-tools/)
(pinned: `esp-web-tools@10.5.2` from unpkg) with one manifest per variant. The page is in Chinese or
English, picked from the browser's languages (any `zh*` first: Chinese, otherwise English); the
switch at the top right overrides it and is remembered in `localStorage` (`pt-lang`). Without
JavaScript both languages are shown. The install dialogs themselves come from ESP Web Tools and
are English only.

Manifests:

| File | Points at |
|---|---|
| `manifest-full.json` | `firmware/full/{bootloader,partitions,boot_app0,firmware,emoji}.bin` |
| `manifest-lite.json` | `firmware/lite/{bootloader,partitions,boot_app0,firmware}.bin` |

Each manifest has one build, `"chipFamily": "ESP32-S3"`, with four parts: bootloader at 0x0,
partition table at 0x8000, boot_app0 at 0xe000 and the app at 0x10000, the same images and offsets
as `pio run -t upload`; `full` has a fifth, the emoji data at 0x650000 (its own partition in
`partitions_full.csv`). They are written separately, not as the merged image, because the merged
image fills the gap between the partition table and boot_app0 with 0xFF, and that gap is the NVS
partition (0x9000-0xdfff) holding WiFi, the device key, saved hosts and the other settings: an
update would clear them. `pio run -e <env> -t mergebin` (`tools/merge_bin.py`) writes the parts to
`dist/<env>/` with `manifest-parts.json`; the workflow copies them to `firmware/<env>/` and puts
those parts into the manifest. Paths are relative to the manifest, so the images must be served
from the same site.

## Why the images are not taken from the GitHub release

The browser downloads the image with `fetch()`. GitHub release downloads
(`github.com/<owner>/<repo>/releases/download/...`) redirect to a storage host that does not send
CORS headers, so the browser refuses them. The workflow therefore deploys the images together
with the page.

## Enabling it

1. Push the repository to GitHub.
2. Settings → Pages → **Build and deployment → Source: GitHub Actions**.
3. Push a tag, e.g. `git tag v0.1.0 && git push origin v0.1.0`. The `build` workflow
   (`.github/workflows/build.yml`) builds both variants, attaches the `.bin` files to the
   release, and its `pages` job publishes `docs/` plus `firmware/{full,lite}/*.bin`
   (the manifests' `"version"` is set from the tag). A manual run (Actions → build → Run
   workflow) deploys the current commit as `dev-<sha>`.
4. The installer is then at `https://<owner>.github.io/paper_terminal/`.

The page needs desktop Chrome or Edge (Web Serial) and https (GitHub Pages provides it).

### Alternative: Pages from the `/docs` folder

Settings → Pages → Source: *Deploy from a branch*, branch `main`, folder `/docs` also serves this
page, but then nothing copies the firmware in: you would have to commit the parts as
`docs/firmware/full/*.bin` and `docs/firmware/lite/*.bin` (about 6 and 4.5 MB) for every release, and remove `*.bin` from `.gitignore` for that folder. The
GitHub Actions source above avoids binaries in git and is the recommended way.

## Testing locally

```sh
pio run -e full -t mergebin && pio run -e lite -t mergebin
mkdir -p docs/firmware && cp -r dist/full dist/lite docs/firmware/
python3 -m http.server -d docs 8000     # http://localhost:8000 (Web Serial allows localhost)
rm -r docs/firmware
```
