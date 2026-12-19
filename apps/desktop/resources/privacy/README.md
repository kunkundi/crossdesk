# Privacy picture presets

The four JPEG files in this directory are original wallpapers generated with
GPT-Image (via the Codex image-generation tool) on 2026-12-20 specifically for
CrossDesk, and distributed under the project's GPL-3.0-only license. They
contain no third-party photographs, artwork, text, logos, trademarks, or code
from other remote desktop products.

- `aurora.jpg` — Aurora Night (极光夜空)
- `dunes.jpg` — Dune Sunset (沙丘落日)
- `tide.jpg` — Moonlit Sea (月夜静海)
- `forest.jpg` — Misty Forest (晨雾森林)

The GPT-Image outputs (1672×941 PNG) were centre-cropped to 16:9 and resized
to 1920×1080 with Pillow Lanczos, then saved as progressive JPEG at quality 88
with 4:2:2 chroma subsampling. See `prompts.md` for the exact prompts.

The desktop build embeds these files through
`apps/desktop/xmake/rules/privacy_picture_assets.lua`, so every installer
and portable package ships the same presets. Users can also import their own
PNG/JPG picture from the privacy screen settings; imported pictures are
re-encoded locally and never uploaded.
