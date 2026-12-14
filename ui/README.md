# VIGIL page, approved 2026-12-14 20:55 IST

Single page, self-contained. It is the approved design: log frame, monochrome photograph of the arm, Archivo 900 on the width axis, one colour at the stop only, numbers from runs.json at load.

## Where it goes

The publish workflow (.github/workflows/qnx.yml, "Assemble the replay site") copies only `ui/index.html`, `ui/capture.json` and the generated `site/runs.json` into the published site. So the page must live at:

    ui/index.html

`ui/index.html` is fully self-contained: the photograph is an inline WebP data URI (1600x1100, 106 KB), the three fonts are inline base64 WOFF2 (Archivo variable 100-900 / width 62-125, JetBrains Mono 400 and 700), and the grain is an inline SVG. It loads nothing but `runs.json`, which it fetches relative to the page, so the generated ledger replaces it with no code change. Nothing else needs copying for it to render.

`ui/index.source.html` is the same page with the assets as separate files, for future editing. It references `fonts.css`, `photos/vigil-hero-photo.png` and `fonts/*.woff2`, all included here. Do not publish this one as-is unless the assets are copied too.

## Assets and provenance

- `ui/photos/vigil-hero-photo.png` / `.webp`: crop of Pexels photo 35280311 by Magda Ehlers, https://www.pexels.com/photo/robotic-arm-in-modern-industrial-setup-35280311/ , Pexels License (free for commercial use, attribution not required, modification allowed), https://www.pexels.com/license/ . Cropped, converted to monochrome, background pushed down, grain added.
- `ui/fonts/ArchivoVar.woff2`: Archivo variable, SIL Open Font License 1.1, from Google Fonts.
- `ui/fonts/JetBrainsMono-400.woff2`, `-700.woff2`: JetBrains Mono, SIL Open Font License 1.1.
- `ui/runs.json`: the current ledger from main, unmodified. The publisher regenerates and replaces it.

## What the page reads from runs.json

`generated`, `run_id`, `deadline_ms`, `runs[].stops[].latency_ms`, `runs[].cfg`, `runs[].isolation`, `runs[].result`, `runs[].fault`, `stops[].reason_name`. Worst supervised stop drives the counter, the hero sentence, the status bar and the record table. Nothing is hardcoded.
