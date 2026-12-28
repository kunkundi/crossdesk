---
name: crossdesk-mcp
description: Install and operate CrossDesk MCP so an agent can view and control a remote computer after the user authorizes a device in the local panel. Use for Codex, Claude Code, or DSH remote desktop tasks, MCP tool choice, and panel troubleshooting.
---

# CrossDesk MCP

Local MCP service (`@chunkdash/crossdesk-mcp`) that lets an agent observe and operate a remote CrossDesk host after the **user** picks a device and grants view or control in a local panel. Docs: [apps/mcp/README.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/mcp/README.md), [apps/mcp/DEVELOPMENT.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/mcp/DEVELOPMENT.md). Client releases synchronize the MCP, CLI and DSH versions. Check the source version with `python3 scripts/version.py show mcp` from the repository root.

## Prerequisites

- **This machine:** Codex desktop/CLI, Claude Code, or DeepSeek Harness (DSH) desktop, with CrossDesk MCP installed for that client.
- **Remote machine:** CrossDesk running, online, with a 9-digit device ID and access password. Grant screen recording / accessibility as required by the host OS.
- Node.js **22+** for Codex and Claude Code (DSH plugin packages bundle what they need).
- Signaling must allow temporary `cli` identities. Trusted-device-only hosts are **not** supported by current MCP.

Never request or pass CrossDesk passwords (or OS unlock passwords) in chat or tool arguments. Credentials stay in the panel / OS keychain.

## Install packages

### Codex and Claude Code

Use Node.js 22+ and a permanent npm project directory. On macOS or Linux, create one with `mkdir -p "$HOME/crossdesk-mcp" && cd "$HOME/crossdesk-mcp" && npm init -y`. Run these commands in the project directory on any supported platform:

```sh
npm install @chunkdash/crossdesk-mcp
npm exec --offline -- crossdesk-mcp doctor --stdio
```

npm installs the matching native CLI via `optionalDependencies`. Keep optional dependencies enabled. The local check should report `automation_protocol: crossdesk-automation/1` and successful `tools/list`. If the native package is missing, run the exact versioned repair command from the diagnostic in the same directory. Use a platform bundle for offline installation with cached dependencies.

Older MCP releases such as 0.2.0 lack `doctor`. Check `npm exec --offline -- crossdesk-mcp --help` before diagnosing a missing binary. For those releases, run the installed platform binary's `doctor --json` directly as described in the [installation guide](https://github.com/kunkundi/crossdesk/blob/dev/apps/mcp/README.md#install-codex). A successful handshake alone does not verify the native CLI in those releases.

Register the server once in the client you use. Substitute the absolute paths to Node and the installed entry point. Find Node with `node -p "process.execPath"` on any platform.

```sh
# Codex desktop
codex mcp add crossdesk -- "/absolute/path/node" "/absolute/path/crossdesk-mcp/node_modules/@chunkdash/crossdesk-mcp/dist/main.js" serve --stdio --panel=browser --browser-launch=host

# Claude Code
claude mcp add --scope user crossdesk -- "/absolute/path/node" "/absolute/path/crossdesk-mcp/node_modules/@chunkdash/crossdesk-mcp/dist/main.js" serve --stdio
```

For Codex CLI with a graphical session, change `--browser-launch=host` to `--browser-launch=system`. For a headless terminal, replace both desktop panel flags with `--panel=terminal`. Claude Code uses automatic panel selection. Restart the client after registration.

### DeepSeek Harness

1. Open a successful [build-cli workflow](https://github.com/kunkundi/crossdesk/actions/workflows/build-cli.yml) run (GitHub login required for artifacts).
2. Download the artifact for this machine, for example `crossdesk-mcp-darwin-arm64`, `crossdesk-mcp-darwin-x64`, `crossdesk-mcp-linux-x64`, `crossdesk-mcp-linux-arm64`, or `crossdesk-mcp-win32-x64`.
3. Unzip and keep the inner `.tgz` (example name `chunkdash-crossdesk-mcp-1.7.14.tgz`).

```sh
dsh plugin --profile desktop add "/absolute/path/chunkdash-crossdesk-mcp-1.7.14.tgz"
```

Restart DSH, confirm `@chunkdash/crossdesk-mcp` is enabled, then ask to open CrossDesk.

## User authorization flow

1. Call `crossdesk_open` and keep the returned `view_id`. For a saved device with prior authorization, use `crossdesk_connect` with its alias and the requested mode.
2. Open any returned `browser_launch_url` immediately, including for an already connected device. In Codex desktop, pass it to `open_in_codex` with `target.type=browser`, `target.url=browser_launch_url`, and `placement=right`. The DSH integration opens it automatically. Treat the launcher as a credential and keep its contents private. If the host cannot open it, show the returned `pairing_command`. For `terminal_command`, ask the user to run it in a separate local terminal. With a local npm installation, invoke those commands with the same absolute Node and entry-point paths used for registration, followed by the returned arguments.
3. For a new authorization, the user chooses the device and grants view or control access in the panel. While they do so, call `crossdesk_get_session` with the `view_id` and `wait_ms=25000`. Repeat on `wait_timed_out` and use the returned `session_id` once ready.

Optional panel choices: save device, remember password, allow future automatic connections (latter two require save device).

## Model tools (agent-facing)

Documented in [apps/mcp/DEVELOPMENT.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/mcp/DEVELOPMENT.md). Core loop:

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

From repo root (see [apps/mcp/DEVELOPMENT.md](https://github.com/kunkundi/crossdesk/blob/dev/apps/mcp/DEVELOPMENT.md)):

```sh
sh apps/cli/scripts/prepare-deps.sh
xmake f -y --CROSSDESK_BUILD_DESKTOP=n --CROSSDESK_BUILD_CLI=y --USE_CUDA=n -m release
xmake build crossdesk-cli
cd apps/mcp && npm ci && npm run build
```

From `apps/mcp`, run `node dist/main.js serve --stdio --native-binary "/absolute/path/to/crossdesk-cli"`. Use the same entry point and arguments when registering a source build with your client.
