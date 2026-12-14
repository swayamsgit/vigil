# VIGIL page, approved 2026-12-14 20:55 IST

Single page, self-contained. It is the approved design: log frame, monochrome photograph of the arm, Archivo 900 on the width axis, one colour at the stop only, numbers from runs.json at load.

## Where it goes

The publish workflow (.github/workflows/qnx.yml, "Assemble the replay site") copies the whole `ui/` tree into the published site, minus `runs.json` and this source file, and then generates `site/runs.json` from the build. So the page must live at:

    ui/index.html

The page is self-contained for images (the photograph is an inline WebP data URI, the grain an inline SVG) and loads only two things from next to itself: the typefaces in `fonts/` and `runs.json`, which it fetches relative to the page so the generated ledger replaces it with no code change. Nothing else needs copying for it to render.

`ui/index.source.html` is a copy of the same file, kept for reading and editing. It is not published.

## Typefaces

The page declares sixteen faces. Four were supplied with the approved design (`ArchivoVar`, `JetBrainsMono-400`, `JetBrainsMono-700`); the other thirteen are named by the design but their files were not in the delivered archive, so they are the same open-source families from Google Fonts at the declared weights: Archivo 400/600, Archivo Black 400, Playfair Display 400/400 italic/700/900, Spectral 300/400/600, Space Grotesk 400/500/700. If the designer's copies differ (optical size, subsetting), drop them in over these filenames and nothing else changes.

## Assets and provenance

- `ui/photos/vigil-hero-photo.png` / `.webp`: crop of Pexels photo 35280311 by Magda Ehlers, https://www.pexels.com/photo/robotic-arm-in-modern-industrial-setup-35280311/ , Pexels License (free for commercial use, attribution not required, modification allowed), https://www.pexels.com/license/ . Cropped, converted to monochrome, background pushed down, grain added.
- `ui/fonts/ArchivoVar.woff2`: Archivo variable, SIL Open Font License 1.1, from Google Fonts.
- `ui/fonts/Archivo-400.woff2`, `Archivo-600.woff2`, `ArchivoBlack-400.woff2`, `PlayfairDisplay-400.woff2`, `PlayfairDisplay-400i.woff2`, `PlayfairDisplay-700.woff2`, `PlayfairDisplay-900.woff2`, `Spectral-300.woff2`, `Spectral-400.woff2`, `Spectral-600.woff2`, `SpaceGrotesk-400.woff2`, `SpaceGrotesk-500.woff2`, `SpaceGrotesk-700.woff2`: SIL Open Font License 1.1, from Google Fonts, latin subsets.
- `ui/fonts/JetBrainsMono-400.woff2`, `-700.woff2`: JetBrains Mono, SIL Open Font License 1.1.
- `ui/runs.json`: the current ledger from main, unmodified. The publisher regenerates and replaces it.

## What the page reads from runs.json

`generated`, `run_id`, `deadline_ms`, `runs[].stops[].latency_ms`, `runs[].stops[].v_before`, `runs[].cfg`, `runs[].role`, `runs[].isolation`, `runs[].result`, `runs[].fault`, `runs[].starvation`, `stops[].reason_name`. Worst supervised stop drives the counter, the hero sentence, the status bar and the record table. A run counts as supervised unless it is the starvation control (`role`, or the missed run in `starvation` on an older ledger). Nothing is hardcoded.
