<div align="center">
  <img src="docs/images/crossdesk-banner.svg" width="420" alt="CrossDesk logo with the icon on the left and a two-tone wordmark on the right" />
  <p>A lightweight, cross-platform remote desktop for computers, browsers, mobile devices, and terminals, with DeskHub for viewing and controlling multiple desktops.</p>
  <p><a href="https://www.crossdesk.cn/">Website</a> · <a href="https://github.com/kunkundi/crossdesk/releases">Download</a> · <a href="#quick-start">Quick start</a> · <a href="#build">Build guide</a> · <a href="https://web.crossdesk.cn/">Open Web Client</a> · <a href="docs/README_ZH.md">中文</a> · <a href="docs/README_RU.md">Русский</a> · <a href="docs/README_JA.md">日本語</a></p>
</div>

<div align="center">

[![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux%20%7C%20iOS%20%7C%20Android%20%7C%20HarmonyOS-blue?style=flat)](#download)

[![Clients](https://img.shields.io/badge/client-Desktop%20%7C%20Mobile%20%7C%20Web%20%7C%20CLI-2ea44f?style=flat)](#download)

[![Release](https://img.shields.io/github/v/release/kunkundi/crossdesk?style=flat)](https://github.com/kunkundi/crossdesk/releases)
[![npm](https://img.shields.io/npm/v/%40chunkdash%2Fcrossdesk-cli?style=flat)](https://www.npmjs.com/package/@chunkdash/crossdesk-cli)
[![Build](https://img.shields.io/github/actions/workflow/status/kunkundi/crossdesk/build.yml?style=flat&label=build)](https://github.com/kunkundi/crossdesk/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/license-GPL--3.0-blue?style=flat)](LICENSE)
[![Stars](https://img.shields.io/github/stars/kunkundi/crossdesk?style=flat&label=stars)](https://github.com/kunkundi/crossdesk/stargazers)

</div>

<p align="center">
  <a href="https://trendshift.io/repositories/17514?utm_source=repository-badge&amp;utm_medium=badge&amp;utm_campaign=badge-repository-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/repositories/17514" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
</p>

<p align="center">
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/daily?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/weekly?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
  <a href="https://trendshift.io/repositories/17514?utm_source=trendshift-badge&amp;utm_medium=badge&amp;utm_campaign=badge-trendshift-17514" target="_blank" rel="noopener noreferrer"><img src="https://trendshift.io/api/badge/trendshift/repositories/17514/monthly?language=C%2B%2B" alt="kunkundi%2Fcrossdesk | Trendshift" width="250" height="55"/></a>
</p>

## Special Sponsors

<table border="1">
<tbody>
  <tr>
    <td align="center" valign="middle" width="176" height="168">
      <a href="https://crossdesk.hualong-ai.com/">
        <img src="docs/images/sponsors/hualongai.png" width="148" height="148" alt="HuaLongAI" />
      </a>
    </td>
    <td valign="middle">
      <p><strong><a href="https://crossdesk.hualong-ai.com/">HuaLongAI</a></strong></p>
      <p>A stable, efficient API relay for Codex, zero-injection Kiro, and Claude models. HuaLongAI sources 100% of its models directly from official providers, with no substitutions. It offers high availability and reports an average SLA above 99.2%. Token-level billing lets you verify each charge. Enterprise contracts and invoices are available.</p>
    </td>
  </tr>
</tbody>
<tbody>
  <tr>
    <td align="center" valign="middle" width="176" height="168">
      <a href="https://zhenapi.ai/p/crossdesk">
        <img src="apps/desktop/src/gui/ui/icons/sponsors/zhenapi.png" width="128" height="128" alt="ZhenAPI.AI" />
      </a>
    </td>
    <td valign="middle">
      <p><strong><a href="https://zhenapi.ai/p/crossdesk">ZhenAPI.AI</a></strong></p>
      <p>A transparent, reliable enterprise-grade LLM API relay supporting the full lineup of Claude, Codex, GPT, Gemini, DeepSeek, and more. 100% official full-power sources with zero substitutions; transparent pay-as-you-go billing with non-expiring credits, free signup trial credit, enterprise contracts, and invoices.</p>
    </td>
  </tr>
</tbody>
<tbody>
  <tr>
    <td align="center" valign="middle" width="176" height="168">
      <a href="https://anwenmao.com/crossdesk?aff=CROSSDESK">
        <img src="docs/images/sponsors/anwenmao.png" width="128" height="128" alt="Anwenmao API" />
      </a>
    </td>
    <td valign="middle">
      <p><strong><a href="https://anwenmao.com/crossdesk?aff=CROSSDESK">Anwenmao API</a></strong></p>
      <p>Anwenmao API — Reliable Access, Effortless AI. Access Claude, GPT, Gemini, DeepSeek and more with full model capabilities and automatic failover. Pay as you go, enjoy credits that never expire, a 5% top-up bonus, and free trial credits for new users.</p>
    </td>
  </tr>
</tbody>
</table>

## Overview

CrossDesk connects your computers from desktop, browser, mobile, and terminal clients, with a desktop wall for viewing and controlling multiple devices together. It is built on [MiniRTC](https://github.com/kunkundi/minirtc) and supports self-hosting.

[Features](#features) · [Download and platforms](#download) · [Build guide](#build) · [Quick start](#quick-start) · [Terminal CLI](#cli) · [Agent / MCP](#mcp) · [Agent skills](#agent-skills) · [Direct IP](#lan-direct) · [Trusted devices](#trusted-devices) · [Preview](#preview) · [User guide](docs/USER_GUIDE_EN.md) · [Self-hosting](#self-hosting) · [Documentation and feedback](#development) · [Sponsor](#sponsor)

<a id="features"></a>

## Features

- **Cross-platform access:** control Windows, macOS, and Linux desktops from computers, browsers, or native iOS / Android clients. HarmonyOS PC and mobile clients are in development.
- **Direct IP over LAN** lets desktop, Android, iOS, and HarmonyOS clients connect using the host’s IP address or hostname, port, and password. The host verifies the connection locally.
- **Terminal controller:** view and control remote desktops by device ID, with ANSI / Kitty / Sixel rendering, zoom and pan, persistent local command mode, a Pi extension, and a build independent of the desktop GUI.
- **DeskHub:** live multi-device previews, groups, enlarged control, group input, and batch file distribution.
- **Video and audio:** The default desktop setting prefers H.265 when both peers support it and falls back to H.264. You can also select H.264 or AV1. Compatible Windows and CUDA-enabled Linux x86-64 systems can encode and decode AV1 in hardware. Supported Macs can decode it in hardware. Native mobile clients with hardware HEVC decoding can receive H.265. Web controllers can receive H.265 or AV1 when the browser supports the host’s selected codec, with H.264 as the fallback. Session controls include remote audio, quality, capture rates up to 144 FPS on supported hosts, and remote display resolution.
- **Everyday controls:** monitor switching, keyboard and mouse input, shortcuts, and text clipboard. A dual-pane file browser supports directory navigation, bidirectional file and folder transfers, drag and drop, and transfer management.
- **Agent / MCP:** authorize an Agent through a local MCP service to observe and operate remote computers, with live monitoring, manual takeover, multiple sessions, clipboard, and file tools. Install the package for your local platform.
- **Trusted devices:** optionally restrict desktop access to trusted device identities in addition to the connection password. Copy and paste pairing information to approve devices before they connect.
- **Deployment:** direct P2P connections, TURN relay, SRTP media encryption, self-hosting, Windows access before sign-in, and Linux headless operation.

<a id="download"></a>

## Download and platform support

Get a package matching your OS and CPU architecture from the [website](https://www.crossdesk.cn/) or [GitHub Releases](https://github.com/kunkundi/crossdesk/releases), or open the [Web Client](https://web.crossdesk.cn/) directly.

| Platform | Support and installation |
| --- | --- |
| Windows | **Control + host**. Windows 10+, x64 and x86. Installer and portable packages for both architectures. [Build instructions](docs/BUILD_EN.md#windows). |
| macOS | **Control + host**. macOS 13.0+; x64 / arm64 `.pkg` for Intel / Apple Silicon |
| Linux | **Control + host**. Ubuntu 20.04+, glibc 2.31 baseline; amd64 / arm64 `.deb` |
| iOS / iPadOS | **Control only**. Install from the [App Store](https://apps.apple.com/app/id6828859211); check the listing for its OS requirements. Current source targets iOS 16.0+ and can also be built and signed locally |
| Android | **Control only**. Android 8.0+, arm64; install the signed APK or build from source |
| HarmonyOS PC (development) | **Control + host**. API 26, arm64. Unsigned HAP from CI or local DevEco build. Physical-device validation is ongoing. |
| HarmonyOS phones / tablets (development) | **Control only**. API 20+, arm64. Unsigned HAP from CI or local DevEco build. Physical-device validation is ongoing. |
| Web | **Control only**. A WebRTC-capable browser; no client installation on the controlling device |
| Terminal CLI (development) | **Control only**. Distribution targets: macOS / Linux (x64, arm64) and Windows (x64). [Install from npm](#cli-npm) or build from source; see the [CLI guide](apps/cli/README.md) (Chinese) for system requirements and compatibility |
| MCP (development) | **Control only**. Operate and watch a remote computer in Codex or DSH. DSH needs one plugin package; Codex also needs Node.js 22+. See [installation and usage](apps/mcp/README.md) (Chinese) |

This README describes the current development branch. Check the release notes for the features included in your download.

- **Linux:** use `crossdesk-linux-…deb` for an existing desktop, or `crossdesk-virtual-desktop-xfce-…deb` for a server needing a separate Xfce desktop. Choose one. See [installation details](docs/USER_GUIDE_EN.md#installation) and [headless operation](docs/HEADLESS_EN.md).
- **macOS:** grant Screen Recording and Accessibility when prompted on first launch. These enable desktop capture and remote keyboard/mouse input. See [permissions](docs/USER_GUIDE_EN.md#installation).
- **iOS:** install from the [App Store](https://apps.apple.com/app/id6828859211). Unsigned GitHub artifacts still require signing; see the [iOS build guide](apps/ios/README.md).
- **HarmonyOS.** The CI workflow builds separate unsigned HAPs for PC and mobile. Sign the package for your device before installing it. [HarmonyOS build and signing guide (Chinese)](apps/harmony/README.md#github-actions-构建)

<a id="build"></a>

## Build guide

The desktop client uses Xmake. Install Git, Xmake 3.1.1 or newer, and the toolchain and dependencies for your platform, then clone the source and submodules:

```bash
git clone --recurse-submodules https://github.com/kunkundi/crossdesk.git
cd crossdesk
```

- **Desktop:** follow the [Windows](docs/BUILD_EN.md#windows), [macOS](docs/BUILD_EN.md#macos), or [Linux](docs/BUILD_EN.md#linux) steps to configure, build, and run. See the [full build guide](docs/BUILD_EN.md) for packaging, signing, and CI configuration.
- **Mobile and HarmonyOS:** [iOS / iPadOS](apps/ios/README.md), [Android](apps/android/README.md), [HarmonyOS phones / tablets](apps/harmony/README.md), and [HarmonyOS PC](apps/harmony/desktop-port/README.md) (Chinese).
- **Terminal and integrations:** [CLI build and usage](apps/cli/README.md) and [MCP build and integration](apps/mcp/DEVELOPMENT.md) (Chinese).

<a id="quick-start"></a>

## Quick start

### Connect by device ID

1. **Prepare the host.** Install and run CrossDesk on the computer to control, select ID mode, and wait for the server-connected status, then find its ID and password under **Local Desktop**.
2. **Connect.** On another computer, enter the host's 9-digit ID and click **Connect**. Native mobile clients and the [Web Client](https://web.crossdesk.cn/) can also connect.
3. **Verify the password.** Enter the host’s password. With a fixed password, you can select **Remember password** and reconnect from **Recent Connections**.

For temporary access from another desktop, open **Fixed password → Temporary password** on the host. Choose an expiry and a connection limit, generate the password, then select **Copy invite**. The recipient enters it in the usual password prompt. Expiry or revocation blocks new connections and leaves active sessions running. ID invitations require a compatible signaling server.

For self-hosting, connect both ends to the same service and update the server before upgrading clients. See the [user guide](docs/USER_GUIDE_EN.md#quick-start) for connection steps and the [FAQ](docs/FAQ.md#english) for connection, video, and input problems.

**If your network requires a proxy**, open **Settings → General → Network** on the desktop and select the system proxy or enter an HTTP or SOCKS5 proxy. On phones and tablets, enter a proxy that allows unauthenticated access under **Settings → Server → Network proxy** and enable **Use proxy for remote sessions**. The proxy must allow access to both the signaling service and the TURN relay. [Proxy setup and checks](docs/USER_GUIDE_EN.md#settings)

<a id="lan-direct"></a>

### Connect directly over LAN

1. **Find the address on the host.** With the default **ID and direct IP** setting, select **IP mode** at the top left to see the address and port. If the host is set to **ID connections only**, select the dual mode under **Settings → General → Network** and save. For a LAN-only setup, you can select **IP direct only** there. Saving that setting closes active ID sessions and stops ID signaling.
2. **Enter the address on the controller.** On a desktop, open the Direct IP view. On a phone or tablet, use **Device ID, IP or hostname** on the home screen. Enter the host’s address and select **Connect**. You can use IPv4, IPv6 or a hostname, such as `192.168.1.20:52888`, `[2001:db8::20]:52888` or `home.example.net`. The default port is `52888`.
3. **Enter the direct IP password.** Use the six-character, case-sensitive fixed password shown on the host. Select **Remember password** to reuse it. Desktop controllers can also use a temporary password generated in the host’s IP mode.

The LAN or VPN must allow TCP and UDP traffic between the devices. By default the host listens on the same port across all local interfaces. Selecting **ID connections only** and saving disconnects active IP sessions and stops listening for new ones. [Addresses, ports and firewall settings](docs/USER_GUIDE_EN.md#lan-direct)

<a id="trusted-devices"></a>

### Allow only trusted devices (optional)

The desktop trusted-device restriction is **off by default** and applies to both ID and direct IP connections. When enabled, the controller must pass the existing password verification and prove possession of a pairing private key recognized by the host. Knowing the ID and password alone does not satisfy this restriction.

1. **Copy pairing information on the controller.** Open **Settings → General → Privacy → Manage trusted devices**. Under **This device’s pairing info**, click **Copy pairing info**.
2. **Add the controller on the host.** Open the same management dialog, paste the information into **Add a trusted device**, and click **Add**. It is saved immediately, with no second confirmation or prior remote connection required.
3. **Enable the restriction on the host.** Return to settings, select **Only allow trusted devices**, and save. Connect by ID or IP and verify the password as usual.

Pairing information contains only the public key, device name, and ID, with no private key or password. Exchange it through a trusted channel. After adding a device, use **View fingerprint** to compare it with the controller. You can also add the local device; the same public key is not added twice. Trust is one-way: to control each other, add the other device on both computers.

Adding or removing a device takes effect immediately. With the restriction enabled, **Remove trust** disconnects that device’s sessions, and an empty list rejects all controllers. The dialog also lets you add connected controllers that have completed identity verification.

**Compatibility:** Use a recent desktop, iOS, Android, or HarmonyOS mobile client with pairing support. On a phone or tablet, copy the pairing information under **Settings → This device’s pairing info** and add it on the host computer. Older clients, the current terminal CLI and MCP cannot connect to a host with this restriction enabled.

Before reinstalling, clearing application data, or moving to another computer, see [identity backup and migration](docs/CONNECTIONS.md#backup) (Chinese). An ID and password alone cannot restore a bound desktop identity; a changed identity must be paired again.

<a id="preview"></a>

## Preview

### Desktop client

To watch without sending keyboard or mouse input, turn on **View only** before connecting. For a disconnected device in the outgoing history, the play button starts a view-only session and the arrow starts control. Switch modes during a session with the monitor-and-eye button.

<p align="center">
  <img src="docs/images/desktop-main-en.png" width="800" alt="ID mode with a View only switch and separate watch and control buttons on each recent device" />
</p>

### Direct IP mode

Select the host’s local address with **Switch IP** or change its listening port with **Edit port**. Enter the other computer’s address on the right. The IP view has its own connection history. Use **…** on an outgoing device card to edit its groups, then use the group filter above the cards.

<p align="center">
  <img src="docs/images/desktop-lan-en.png" width="800" alt="Direct IP mode with the local listening address, remote address field, and recent device group filter" />
</p>

<a id="deskhub"></a>

### DeskHub

Choose **Add → Add by device ID** or **Add → Add by IP** to build a wall of devices. For a LAN host, enter its address and direct IP password. View devices by group, click a preview to enlarge it, and take control when needed. Batch actions include connecting, muting, and sending files. In **Settings → DeskHub → Total bandwidth**, set a shared video budget for compatible devices. Enlarged views get priority over thumbnails.

<p align="center">
  <img src="docs/images/desktop-deskhub-en.png" width="960" alt="DeskHub with six remote desktops and its management toolbar" />
</p>

Group control sends input to all connected devices. Closing DeskHub keeps separate remote control windows connected and disconnects devices viewed only in DeskHub. See the [DeskHub user guide](docs/USER_GUIDE_EN.md#deskhub) for details.

<a id="dual-pane-file-transfers"></a>

### Transfer files and folders

Open the folder button in the session toolbar to browse local and remote directories side by side. Select files or folders and drag them between panes. The task list shows progress and lets you cancel a transfer.

With both desktops updated, you can also drag items between a local file manager and the main remote session window. Drop on a folder to copy into it, or on empty space to copy into the open directory. Supported file managers include Windows File Explorer, macOS Finder, and single-tab GNOME Files on X11 with accessibility enabled. [File transfers and permissions](docs/USER_GUIDE_EN.md#browse-directories-and-transfer-files)

<p align="center">
  <img src="docs/images/desktop-files-en.png" width="960" alt="Dual-pane file transfer with local and remote paths, file lists, send controls, and a transfer task" />
</p>

<a id="session"></a>
<a id="settings"></a>

## Session controls and settings

Use the title-bar tabs to switch remote monitors. Detach a tab to view that monitor full screen in its own window, then close the window to return the tab. **Network** shows the platforms and CrossDesk versions at both ends and the host’s capture method. The toolbar also lets you toggle the privacy screen. When automatic locking is off, the last controller can choose **Lock and disconnect** if the host supports locking.

To use your microphone in a meeting or recording app on the host, click the microphone button in the desktop session toolbar or select **Share microphone** from the floating menu on iOS, Android or HarmonyOS. Sharing starts off for each new host. After you successfully share audio, the controller will try to resume sharing on the next connection to that host unless you turn it off. One controller at a time can share its microphone with a host. [Microphone setup for Windows, macOS and Linux hosts](docs/USER_GUIDE_EN.md#microphone-forwarding)

For Windows, macOS, and Linux X11 hosts, **Video settings → Resolution** selects a mode supported by the current remote display without reconnecting. Desktop and native mobile controllers remember confirmed choices and reapply them on reconnection when still supported. When the last controller disconnects, the host restores the display mode used before the first change in that connection period. Linux requires X11 capture and RandR; Wayland / XWayland resolution changes are not currently supported.

<p align="center">
  <img src="docs/images/desktop-stream-video-settings-en.png" width="960" alt="Two monitor tabs, session toolbar, and video settings with resolution and capture rates up to 144 fps" />
</p>

- [Session controls](docs/USER_GUIDE_EN.md#session): toolbar, text clipboard, received files, and privacy screens.
- [Client settings and updates](docs/USER_GUIDE_EN.md#settings): general options, DeskHub video settings, and version checks.
- [DeskHub guide](docs/deskhub.md) (Chinese): organize devices, use group control, distribute files, and reduce bandwidth use.

<a id="cli"></a>

## Terminal client CLI

`crossdesk-cli` connects to a host by its 9-digit device ID and starts in read-only, silent mode. Standard terminals use ANSI character rendering; terminals supporting the Kitty or Sixel graphics protocol can display pixel graphics. The CLI supports monitor selection, quality settings, detail zoom, panning, and optional keyboard/mouse control. It builds independently of the desktop GUI. The host still needs CrossDesk and a capturable graphical session, and the signaling service must support temporary `cli` identities.

### Display preview

<table>
  <tr>
    <th width="50%">ANSI character rendering</th>
    <th width="50%">Kitty pixel graphics</th>
  </tr>
  <tr>
    <td><img src="docs/images/cli-ansi-overview.png" width="480" alt="CrossDesk CLI ANSI quadrant overview, with read-only mode and connection status at the top and shortcuts at the bottom" /></td>
    <td><img src="docs/images/cli-kitty-overview.png" width="480" alt="CrossDesk CLI Kitty protocol overview of the same remote desktop, rendered as pixels with the status bar and shortcuts" /></td>
  </tr>
  <tr>
    <td>Colored characters show the desktop in standard terminals; use <code>+/-</code> or the wheel to zoom at the mouse position.</td>
    <td>Pixel graphics display the desktop in terminals supporting the Kitty graphics protocol, such as Ghostty.</td>
  </tr>
</table>

ANSI displays characters; Kitty displays pixels. Appearance depends on terminal support, font, and window size.

<a id="cli-npm"></a>

### Install from npm and connect

Install **Node.js 22 or later** and npm, then get [@chunkdash/crossdesk-cli](https://www.npmjs.com/package/@chunkdash/crossdesk-cli). npm selects the native executable for your OS and CPU architecture; Xmake and a C++ toolchain are not required.

```sh
npm install -g @chunkdash/crossdesk-cli@latest
crossdesk-cli doctor --json
crossdesk-cli 123456789
```

Replace `123456789` with the host's 9-digit device ID and enter its password at the hidden prompt. Connections start in read-only, silent mode; `doctor` checks the local environment without connecting. To update, run `npm install -g @chunkdash/crossdesk-cli@latest` again.

You can also use `npx` without a global installation. The first run downloads the matching platform package:

```sh
npx @chunkdash/crossdesk-cli@latest doctor --json
npx @chunkdash/crossdesk-cli@latest 123456789
```

Install the main `@chunkdash/crossdesk-cli` package with npm optional dependencies enabled; do not add `--omit=optional`. Installing a platform package alone does not register the `crossdesk-cli` command. See the [npm distribution guide](apps/cli/docs/npm-distribution.md) (Chinese) for platform requirements, migration from older packages, and troubleshooting.

### Everyday controls

Connections start read-only and silent. Press `c` in read-only mode to enable keyboard and mouse input, `+/-` or the wheel to zoom, and `f` to restore the full desktop. **To quit while controlling the host, press `Ctrl+]`, then `q`**; ordinary keys otherwise go to the remote computer.

```sh
# Character graphics in a standard terminal
crossdesk-cli 123456789 --renderer ansi

# Pixel graphics in a terminal supporting the Kitty graphics protocol
crossdesk-cli 123456789 --renderer kitty
```

The terminal viewer and bridge use device IDs. They do not support audio playback, file transfer, clipboard synchronization, or hosts requiring trusted-device pairing. The native [agent](apps/cli/docs/automation-protocol.md#direct-ip) and MCP also support direct IP over a LAN or VPN. The host needs CrossDesk and an available desktop session. Self-hosted servers must support CLI connections.

[Complete CLI guide](apps/cli/README.md) · [Options, Pi extension, and source builds](apps/cli/docs/terminal-client.md) · [Installation troubleshooting](apps/cli/docs/npm-distribution.md) (Chinese)

<a id="mcp"></a>

## Agents and MCP

[CrossDesk MCP](apps/mcp/README.md) lets you request remote tasks in a Codex or DeepSeek Harness chat and watch the remote screen on the right. Run CrossDesk on the remote computer, follow the installation guide for your local app below, then choose and authorize the device in the panel.

<p align="center">
  <img src="docs/images/mcp-minesweeper.gif" width="784" alt="Codex uses CrossDesk MCP to connect to a remote Mac mini and win a game of Intermediate Minesweeper in its browser" />
</p>

| Host | Installation and configuration | Remote video |
| --- | --- | --- |
| Codex desktop | [Codex setup](apps/mcp/README.md#install-codex) (Chinese): register the MCP server; no extra plugin | The Agent opens the built-in browser on the right |
| DeepSeek Harness desktop (DSH) | [DSH setup](apps/mcp/README.md#install-dsh) (Chinese): install one platform plugin package; MCP registration is automatic | The plugin opens the current chat's browser sidebar automatically |

1. For Codex, run `npm install @chunkdash/crossdesk-mcp` in a dedicated directory and follow the [setup and verification guide](apps/mcp/README.md#install-codex). npm installs the native CLI as an optional dependency. For DSH, download the [platform plugin](apps/mcp/README.md#install-package).
2. Ask the Agent to open CrossDesk. Choose a device and enter its password in the local monitoring panel, then grant view-only or control access. Saving a password and allowing future automatic connections are separate choices.
3. The Agent uses screenshots, keyboard and mouse actions, and structured desktop tools. You can watch live, pause the Agent, take over manually, or disconnect.

The service supports up to 8 concurrent device sessions, multi-display observation, remote text clipboard, file browsing and transfers, audio, system locking, and unlocking with a password entered locally. Window and accessibility actions depend on the remote platform and permissions; some tools require an updated host. Browser, terminal, and MCP Apps panels have different host requirements. See the [MCP guide](apps/mcp/README.md) (Chinese) for configuration and compatibility.

<a id="agent-skills"></a>

## Agent skills plugin

Install the CrossDesk plugin to add four skills covering desktop connections, the terminal CLI, MCP, and building from source.

```sh
# Codex
codex plugin marketplace add kunkundi/crossdesk
codex plugin add crossdesk@crossdesk

# Claude Code
claude plugin marketplace add kunkundi/crossdesk
claude plugin install crossdesk@crossdesk
```

For a manual installation, copy the four folders from the [plugin’s skills directory](plugins/crossdesk/skills/) into your agent’s skills directory.

Remote control is optional. To enable it, install `@chunkdash/crossdesk-mcp` and register its Node entry point in your client. See the [MCP skill setup instructions](plugins/crossdesk/skills/crossdesk-mcp/SKILL.md#install-packages).

<a id="mobile"></a>

## Mobile and HarmonyOS

On iOS, Android, and HarmonyOS, choose **… → View only** on a recent device card to watch its desktop. In mouse mode, tap with two fingers to right-click, slide them together to scroll, or pinch to zoom the local view. Turn on **Pin pointer** with the virtual mouse to drag the desktop beneath a fixed pointer.

On a compatible host, **Native touch** sends gestures to the remote app, so you can pinch to zoom a map or photo. **Game mode** provides a configurable stick and action buttons. [Mobile gestures and host requirements](docs/USER_GUIDE_EN.md#mobile-input)

<a id="ios"></a>

### iOS / iPadOS

Install the native controller from the [App Store](https://apps.apple.com/app/id6828859211). It supports touch and a virtual mouse, multiple monitors, remote audio, file transfers, and text clipboard. In the floating **Clipboard** panel, enter or paste up to 128 KiB of text and tap **Send text**. Focus a field on the host, then tap **Paste to remote**. Video settings can change supported remote display resolutions and remember confirmed choices. iPhone and iPad cannot currently act as remote hosts; in-app update checks point to the App Store.

[User guide](docs/USER_GUIDE_EN.md#ios) · [Build and signing](apps/ios/README.md)

<a id="android"></a>

### Android

The native controller supports touch, external keyboards and mice, monitor switching, file transfers, text clipboard, and video settings. By default, switching apps opens Picture in Picture when available. You can turn this off in Settings. When Picture in Picture is inactive, the client tries to keep the session connected with a foreground service and notification. Use the floating menu to toggle the computer’s privacy screen. Android phones and tablets cannot currently act as hosts.

[User guide](docs/USER_GUIDE_EN.md#android) · [Build from source](apps/android/README.md) (Chinese)

<a id="harmonyos"></a>

### HarmonyOS (development)

The PC client acts as both controller and host, sharing the desktop UI and DeskHub. Phones and tablets use a native ArkUI controller with touch, external input devices, monitors, text clipboard, and file transfers. PC screen capture and input control require system authorization. Physical-device and long-session validation are ongoing.

[Usage and limits](docs/USER_GUIDE_EN.md#harmonyos) · [Build and signing](apps/harmony/README.md) · [PC guide](apps/harmony/desktop-port/README.md) · [Mobile features](apps/harmony/MOBILE_PARITY.md) (platform guides in Chinese)

<a id="windows-service"></a>

## Unattended and headless access

- **Windows:** CrossDesk Service supports lock screens, sign-in, and secure desktops. Enable **Auto Start** in an installed Release build to connect before sign-in. In ID mode the same ID and password work before and after sign-in. In **IP direct only** mode, use the host’s LAN address, port and direct IP password, even if it has never obtained a device ID. After sign-in, the client starts in the system tray, and the existing remote connection continues. Portable and Debug builds do not offer this switch. Without a monitor, the host attempts to prepare a virtual display and restore a previously recorded resolution. See the [Windows unattended guide](docs/USER_GUIDE_EN.md#windows-service) for capabilities, limits, and commands.
- On **macOS**, CrossDesk can automatically create a virtual display on a signed-in Mac with no monitor attached. This feature is built into CrossDesk and uses code adapted from [Snug 2.8.0](https://github.com/zephyr4123/snug/tree/v2.8.0).
- **Linux** headless console hosts accept connections by device ID and can share an existing desktop or start a separate Xvfb / Xfce session. Starting the console with an IP-only configuration causes it to exit. [Linux headless operation](docs/HEADLESS_EN.md)

<a id="self-hosting"></a>

## Self-hosting

Host your own signaling and TURN services, then enable them under **Settings → General → Signaling server**. Both the controller and host must use the same service.

[Deployment guide](docs/SELF_HOSTING_EN.md) · [Client setup](docs/USER_GUIDE_EN.md#self-hosting) · [Server source](https://github.com/kunkundi/crossdesk-server) · [Web client deployment](https://github.com/kunkundi/crossdesk-web-client)

<a id="development"></a>

## Documentation and feedback

- [Documentation index](docs/README.md) (Chinese): find help by task.
- [User guide](docs/USER_GUIDE_EN.md): installation, connections, session controls, settings, and unattended access.
- [FAQ](docs/FAQ.md#english): connection failures, blank video, permissions, and received files.
- [Connections and trusted devices](docs/CONNECTIONS.md) (Chinese): connection modes, pairing, and identity migration.
- [Client updates](docs/UPDATER.md) (Chinese): check, install, and recover from update failures.
- [Build from source](docs/BUILD_EN.md): dependencies, compilation, packaging, and signing.
- [Architecture and integration](docs/README.md#构建与集成) (Chinese): GUI and connection architecture, CLI / MCP interfaces, and platform support.
- [Versions and releases](docs/VERSIONING.md) (Chinese): component version synchronization, release numbering, and update manifests.

On a desktop, open **Main menu → Feedback & suggestions → Export diagnostic logs**. For ID connection issues on iOS, Android or HarmonyOS mobile, open **Settings → About** to copy the diagnostic ID or the last error details. Include the time of the failure, both operating systems and client versions, the connection mode, and steps to reproduce. Review logs and screenshots for private information before sharing. [Report an issue](https://github.com/kunkundi/crossdesk/issues) · [Desktop diagnostic logs](docs/USER_GUIDE_EN.md#feedback)

<a id="sponsor"></a>

## Sponsors and support

### Backers

<p>
  <a href="https://afdian.com/u/41c14324f4b511ee8d785254001e7c00"><img src="docs/images/backers/tantiancheng.png" width="48" height="48" alt="TanTianCheng" /></a>
  <a href="https://afdian.com/u/0229e818d9a711f1b32852540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_KwnM" /></a>
  <a href="https://afdian.com/u/1dfe098add7011f180f252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_k7rE" /></a>
  <a href="https://afdian.com/u/52890a84df4011f1be6a525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_52890" /></a>
  <a href="https://afdian.com/u/49d40918e87311efb07a5254001e7c00"><img src="docs/images/backers/xs-guend.png" width="48" height="48" alt="XS.GUEND" /></a>
  <a href="https://afdian.com/u/e9addbece5b211f1970052540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_e9add" /></a>
  <a href="https://afdian.com/u/ec7329c4bc1511eda50252540025c377"><img src="docs/images/backers/afdian-avatar-yellow.png" width="48" height="48" alt="爱发电用户_ucXS" /></a>
  <a href="https://afdian.com/u/16035876e7dd11f19a125254001e7c00"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_Bvxr" /></a>
  <a href="https://afdian.com/u/16e41a40e81011f1916a52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_YBPw" /></a>
  <a href="https://afdian.com/u/71c92d5ea13f11ed9aa55254001e7c00"><img src="docs/images/backers/wang-songya.png" width="48" height="48" alt="汪凇涯" /></a>
  <a href="https://afdian.com/u/6015f4c0e88011f184be525400c8052f"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="Google" /></a>
  <a href="https://afdian.com/u/6d43b79ce9b411f198c952540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_6d43b" /></a>
  <a href="https://afdian.com/u/415f656eea1711f187dd52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_3kYf" /></a>
  <a href="https://afdian.com/u/24dcb50cebc211f1a8a852540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_24dcb" /></a>
  <a href="https://afdian.com/u/7ce8a018ebcb11f1ad9352540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_7ce8a" /></a>
  <a href="https://afdian.com/u/c01fb29cc9c011efa6c052540025c377"><img src="docs/images/backers/trixie.png" width="48" height="48" alt="Trixie" /></a>
  <a href="https://afdian.com/u/42db1258ebed11f18cfa5254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_42db1" /></a>
  <a href="https://afdian.com/u/6120c182ed4011f1ae825254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_6120c" /></a>
  <a href="https://afdian.com/u/e5a5e57aedf611f1b87652540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_e5a5e" /></a>
  <a href="https://afdian.com/u/844f0920ee2111f19d6352540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_844f0" /></a>
  <a href="https://afdian.com/u/f35b8612ee2711f1ba1b52540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_dSmB" /></a>
  <a href="https://afdian.com/u/861c9382997911f1912252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="SuMoSanks" /></a>
  <a href="https://afdian.com/u/dcfb2540eec111f18d5252540025c377"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_dcfb2" /></a>
  <a href="https://afdian.com/u/ddc95510eed411f19c055254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_ddc95" /></a>
  <a href="https://afdian.com/u/2be8617aeef111f1a43452540083324c"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_2be86" /></a>
  <a href="https://afdian.com/u/3a824faeff2811ee887a52540025c377"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_hwHR" /></a>
  <a href="https://afdian.com/u/16a108aa270b11eea9bf5254001e7c00"><img src="docs/images/backers/nanluozijiang.png" width="48" height="48" alt="南锣子酱" /></a>
  <a href="https://afdian.com/u/4bfbec86f04811f1a858525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_4bfbe" /></a>
  <a href="https://afdian.com/u/0e229e00f21411f1bc7e525400c8052f"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_0e229" /></a>
  <a href="https://afdian.com/u/916da47893b711f1b3795254001e7c00"><img src="docs/images/backers/afdian-avatar-purple.png" width="48" height="48" alt="爱发电用户_Wmfc" /></a>
  <a href="https://afdian.com/u/b59cc536f32011f1bf00525400c8052f"><img src="docs/images/backers/afdian-avatar-blue.png" width="48" height="48" alt="爱发电用户_pwUN" /></a>
</p>

### Become a sponsor

If CrossDesk is useful to you, consider sponsoring its continued development, cross-platform testing, and maintenance through one of the platforms below. Thank you for your support!

[![Ko-fi](https://img.shields.io/badge/Ko--fi-FF6433?logo=kofi&logoColor=white)](https://ko-fi.com/kunkundi)
[![GitHub Sponsors](https://img.shields.io/badge/GitHub_Sponsors-C93C45?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/kunkundi)
[![AFDIAN](https://img.shields.io/badge/AFDIAN-946CE6?logo=afdian&logoColor=white)](https://afdian.com/a/kunkundi)

## Acknowledgements and license

Thanks to [HelloGitHub](https://hellogithub.com/), [Ruanyf Weekly](https://github.com/ruanyf/weekly), and the [LinuxDo](https://linux.do) community for featuring CrossDesk and contributing feedback.

Copyright (c) 2026 JUNKUN DI.

CrossDesk is licensed under [GPL-3.0-only](LICENSE). See the [Privacy Policy](PRIVACY.md#english).

### Code signing policy

CrossDesk uses SignPath.io to sign official Windows releases built from this repository.

**Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).**

- **Committers and reviewers:** [kunkundi](https://github.com/kunkundi)
- **Approvers:** [kunkundi](https://github.com/kunkundi)
