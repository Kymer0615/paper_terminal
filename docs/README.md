# Web installer (GitHub Pages)

`docs/` is the browser installer: `index.html` uses [ESP Web Tools](https://esphome.github.io/esp-web-tools/)
(pinned: `esp-web-tools@10.5.2` from unpkg) with one manifest per variant:

| File | Points at |
|---|---|
| `manifest-full.json` | `firmware/paper_terminal-full.bin` |
| `manifest-lite.json` | `firmware/paper_terminal-lite.bin` |

Each manifest has one build, `"chipFamily": "ESP32-S3"`, with a single part at `"offset": 0`: the
merged image (bootloader + partition table + boot_app0 + app) that the workflow builds with
`esptool.py merge_bin`. Paths are relative to the manifest, so the images must be served from the
same site, under `firmware/`, with the same names as the release assets.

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
   release, and its `pages` job publishes `docs/` plus `firmware/paper_terminal-{full,lite}.bin`
   (the manifests' `"version"` is set from the tag). A manual run (Actions → build → Run
   workflow) deploys the current commit as `dev-<sha>`.
4. The installer is then at `https://<owner>.github.io/paper_terminal/`.

The page needs desktop Chrome or Edge (Web Serial) and https (GitHub Pages provides it).

### Alternative: Pages from the `/docs` folder

Settings → Pages → Source: *Deploy from a branch*, branch `main`, folder `/docs` also serves this
page, but then nothing copies the firmware in: you would have to commit the images as
`docs/firmware/paper_terminal-full.bin` and `docs/firmware/paper_terminal-lite.bin` (about 6 and
4.5 MB) for every release, and remove `*.bin` from `.gitignore` for that folder. The
GitHub Actions source above avoids binaries in git and is the recommended way.

## Testing locally

```sh
pio run -e full -t mergebin && pio run -e lite -t mergebin
mkdir -p docs/firmware && cp dist/*.bin docs/firmware/
python3 -m http.server -d docs 8000     # http://localhost:8000 (Web Serial allows localhost)
rm -r docs/firmware
```
