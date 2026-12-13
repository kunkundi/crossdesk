---
name: crossdesk-cli
description: Install and run CrossDesk’s terminal controller (crossdesk-cli). Use when connecting to a remote desktop from a terminal, choosing ANSI/Kitty/Sixel renderers, running doctor, or building the CLI from source.
---

# CrossDesk CLI

`crossdesk-cli` connects to a host by its **9-digit device ID**. Sessions start **read-only and silent**. The host must run CrossDesk with a capturable desktop; the signaling service must allow temporary `cli` identities. Docs: [apps/cli/README.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/cli/README.md), [apps/cli/docs/terminal-client.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/cli/docs/terminal-client.md), help from `crossdesk-cli --help`.

## Install (no toolchain)

Needs **Node.js 22+** and npm. Install the umbrella package so optional platform binaries are pulled:

```sh
npm install -g @chunkdash/crossdesk-cli@latest
crossdesk-cli doctor --json
```

Or without a global install:

```sh
npx @chunkdash/crossdesk-cli@latest doctor --json
npx @chunkdash/crossdesk-cli@latest 123456789
```

Do not use `--omit=optional`. Installing only a platform package does not register the `crossdesk-cli` command.

## Connect

Replace `123456789` with a real ID. Password is typed at a **hidden local prompt** (no password flag):

```sh
crossdesk-cli 123456789
crossdesk-cli 123456789 --renderer ansi
crossdesk-cli 123456789 --renderer kitty
crossdesk-cli 123456789 --renderer sixel --fps 8
crossdesk-cli 123456789 --quality balanced --fps 8
crossdesk-cli 123456789 --display 1
crossdesk-cli 123456789 --proxy http://proxy.example:8080
crossdesk-cli 123456789 --server your-server.example --port 9099
```

`view <id>` is a compatibility alias for the same connection options.

### Documented options (from `--help`)

| Option | Notes |
| --- | --- |
| `--renderer auto\|ansi\|kitty\|sixel` | `auto` prefers Kitty, then Sixel, then ANSI |
| `--fps 1..30` | Local output target; default 30 without explicit `--fps` |
| `--display 0..63` | Zero-based monitor index |
| `--control` | Start with keyboard/mouse control enabled |
| `--proxy URL` | HTTP or SOCKS5 proxy for signaling / TURN |
| `--server host` / `--port 1..65535` | Self-hosted signaling (default port example in help: `9099`) |
| `--quality low\|balanced\|high\|ultra` | Default `high` (up to 1920×1080); `ultra` up to 3840×2160 |
| `--ansi-detail quadrant\|half` | Default `quadrant` |
| `--zoom 1..32\|native` | Fit zoom or native detail |
| `--cell-aspect auto\|0.2..2` | Character width/height |

Proxy credentials: env `CROSSDESK_NETWORK_PROXY`, `CROSSDESK_PROXY_USERNAME`, `CROSSDESK_PROXY_PASSWORD` (preferred over embedding secrets in the URL).

Other commands:

```sh
crossdesk-cli doctor [--json]
crossdesk-cli diagnostics [--server host] [--port 9099] [--last-failure]
crossdesk-cli bridge --stdio [--password-fd 3] [--server host] [--port 9099]
crossdesk-cli agent --stdio [--password-fd 3] [--video-ws] [--server host] [--port 9099]
```

`bridge` and `agent` are machine interfaces (`--stdio`); interactive viewing uses the device-ID form above.

## Session keys

| Action | Key |
| --- | --- |
| Enable control (from read-only) | `c` |
| Zoom | `+` / `=` / `-` or wheel (read-only) |
| Full desktop | `f` |
| Pan | arrows or `i`/`j`/`k`/`l` |
| Local command mode | `Ctrl+]` |
| Quit while controlling | `Ctrl+]`, then `q` |
| Quit while read-only | `q` or `Ctrl+C` |

## Limits

No IP-direct connections, audio playback, clipboard sync, or file transfer in the CLI. Hosts with trusted-device restriction enabled are unsupported. Self-hosted servers must support CLI temporary identities.

## Build from this repo

From the repository root:

```sh
./apps/cli/scripts/prepare-deps.sh
xmake f -y --CROSSDESK_BUILD_DESKTOP=n --CROSSDESK_BUILD_CLI=y --USE_CUDA=n -m release
xmake build crossdesk-cli
xmake run crossdesk-cli doctor --json
```

Binary path pattern: `build/<platform>/<arch>/release/crossdesk-cli` (`.exe` on Windows).
