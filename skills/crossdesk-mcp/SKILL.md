---
name: crossdesk-mcp
description: Install and operate CrossDesk MCP so an agent can view and control a remote computer after the user authorizes a device in the local panel. Use for Codex/DSH remote desktop tasks, MCP tool choice, and panel troubleshooting.
---

# CrossDesk MCP

Local MCP service (`@chunkdash/crossdesk-mcp`) that lets an agent observe and operate a remote CrossDesk host after the **user** picks a device and grants view or control in a local panel. Docs: `apps/mcp/README.md`, `apps/mcp/DEVELOPMENT.md`. Package version tracks the CLI/MCP group (currently `0.2.0` in-tree).

## Prerequisites

- **This machine:** Codex desktop/CLI or DeepSeek Harness (DSH) desktop, plus a CrossDesk MCP platform package for the local OS/CPU.
- **Remote machine:** CrossDesk running, online, with a 9-digit device ID and access password. Grant screen recording / accessibility as required by the host OS.
- Node.js **22+** when using Codex (DSH plugin packages bundle what they need).
- Signaling must allow temporary `cli` identities. Trusted-device-only hosts are **not** supported by current MCP.

Never request or pass CrossDesk passwords (or OS unlock passwords) in chat or tool arguments. Credentials stay in the panel / OS keychain.

## Install packages

1. Open a successful [build-cli workflow](https://github.com/kunkundi/crossdesk/actions/workflows/build-cli.yml) run (GitHub login required for artifacts).
2. Download the artifact for this machine, for example `crossdesk-mcp-darwin-arm64`, `crossdesk-mcp-darwin-x64`, `crossdesk-mcp-linux-x64`, `crossdesk-mcp-linux-arm64`, or `crossdesk-mcp-win32-x64`.
3. Unzip and keep the inner `.tgz` (example name `chunkdash-crossdesk-mcp-0.2.0.tgz`).

### DeepSeek Harness

```sh
dsh plugin --profile desktop add "/absolute/path/chunkdash-crossdesk-mcp-0.2.0.tgz"
```

Restart DSH, confirm `@chunkdash/crossdesk-mcp` is enabled, then ask to open CrossDesk.

### Codex

```sh
mkdir -p "$HOME/crossdesk-mcp" && cd "$HOME/crossdesk-mcp"
npm init -y
npm install "/absolute/path/chunkdash-crossdesk-mcp-0.2.0.tgz"
node node_modules/@chunkdash/crossdesk-mcp/dist/main.js --help
```

Add to `~/.codex/config.toml` (use absolute paths; no `~`):

```toml
[mcp_servers.crossdesk]
command = "/absolute/path/node"
args = [
  "/absolute/path/crossdesk-mcp/node_modules/@chunkdash/crossdesk-mcp/dist/main.js",
  "serve", "--stdio",
  "--panel=browser", "--browser-launch=host"
]
enabled = true
startup_timeout_sec = 30
tool_timeout_sec = 90
```

For Codex CLI without a host sidebar, use `--browser-launch=system`. On Windows PowerShell, resolve Node with `(Get-Command node).Source`.

If this agent plugin’s bundled `.mcp.json` is active, it expects a `crossdesk-mcp` executable on `PATH` that accepts `serve --stdio --panel=browser --browser-launch=host` (the package `bin`).

## User authorization flow

1. Call / ask to open CrossDesk so the panel appears (`crossdesk_open`).
2. User enters device ID and password in the panel; chooses view-only or allow agent control.
3. Wait with `crossdesk_get_session` and the returned `view_id` (`wait_ms` up to `25000`). Do not ask the user to type a chat confirmation.
4. If `browser_launch_url` is returned, open that **local** launcher with the host browser tool immediately; do not read or upload launcher contents.

Optional panel choices: save device, remember password, allow future automatic connections (latter two require save device).

## Model tools (agent-facing)

Documented in `apps/mcp/DEVELOPMENT.md`. Core loop:

| Tool | Role |
| --- | --- |
| `crossdesk_open` | Open panel; returns `view_id` |
| `crossdesk_list_devices` | Local device book / auth summary |
| `crossdesk_connect` | Connect by **saved authorized alias** only |
| `crossdesk_get_session` | Status / wait (`session_id` **or** `view_id`) |
| `crossdesk_list_sessions` | Up to 8 concurrent sessions |
| `crossdesk_screenshot` / `crossdesk_wait` | Observe |
| `crossdesk_action` | Mouse/keyboard (`move`, `click`, `type_text`, `hotkey`, `sequence`, …) |
| `crossdesk_desktop` / `crossdesk_desktop_action` / `crossdesk_wait_ui` | Structured UI when the host supports it |
| `crossdesk_files_*` / `crossdesk_clipboard_*` | Files and text clipboard when authorized |
| `crossdesk_unlock` | Lock-screen unlock via saved system password or panel |
| `crossdesk_disconnect` | Tear down |

Destructive-leaning tools include `crossdesk_action`, `crossdesk_unlock`, `crossdesk_clipboard_set`, `crossdesk_files_transfer`, `crossdesk_files_cancel`, `crossdesk_system_command`, and `crossdesk_drag_across`. Prefer screenshots after actions; reuse `operation_id` only to query an in-flight request, never to blindly retry uncertain input.

## Source builds

From repo root (see `apps/mcp/DEVELOPMENT.md`):

```sh
sh apps/cli/scripts/prepare-deps.sh
xmake f -y --CROSSDESK_BUILD_DESKTOP=n --CROSSDESK_BUILD_CLI=y --USE_CUDA=n -m release
xmake build crossdesk-cli
cd apps/mcp && npm ci && npm run build
```

Run with absolute `--native-binary` pointing at the built `crossdesk-cli`, or set `CROSSDESK_NATIVE_BINARY`. Example Codex args use `apps/mcp/dist/main.js` plus `serve --stdio --panel=browser --browser-launch=host --native-binary <path>`.
