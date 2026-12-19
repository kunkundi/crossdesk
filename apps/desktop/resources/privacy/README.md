# Privacy picture presets

The four JPEG files in this directory are original procedurally generated
artwork created for CrossDesk and distributed under the project's
GPL-3.0-only license. They do not contain third-party images, text, logos,
trademarks, or code from other remote desktop products.

- `aurora.jpg` — Aurora Night
- `dunes.jpg` — Dune Sunset
- `tide.jpg` — Moonlit Sea
- `forest.jpg` — Misty Forest

Regenerate them with:

```sh
python3 apps/desktop/resources/privacy/generate.py
```

The desktop build embeds these files through
`apps/desktop/xmake/rules/privacy_picture_assets.lua`, so every installer
and portable package ships the same presets. Users can also import their own
PNG/JPG picture from the privacy screen settings; imported pictures are
re-encoded locally and never uploaded.
