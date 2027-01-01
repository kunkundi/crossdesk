# Linux headless operation

[README](../README.md) · [中文](HEADLESS.md)

CrossDesk can reuse an existing X11 desktop or create a separate Xvfb desktop on a Linux host without a monitor. Capture, input, cursor and clipboard use the same display.

Choose the mode that matches what you want to see:

- For the X11 sign-in screen after boot, [enable Auto Start](USER_GUIDE_EN.md#linux-x11-login).
- **Existing desktop and open apps:** start normally using the first section below.
- **A separate desktop on a server:** use [Create a separate virtual desktop](#create-a-separate-virtual-desktop).
- **Keep it running after closing the terminal:** see [Run as a service](#run-as-a-service).

Use the [installation guide](USER_GUIDE_EN.md#installation) to choose the standard or virtual-desktop DEB. Headless mode is a host mode; to control another computer from a terminal, use the [CLI](../apps/cli/README.md).

## Preserve the existing desktop and applications

Start CrossDesk normally. It automatically discovers and selects your existing desktop, preserving its Dock, panel, wallpaper and open applications. No display number or `DISPLAY` configuration is required:

```bash
crossdesk
# Source build:
xmake r crossdesk
```

With multiple desktops, selection prefers the startup environment's desktop, then the current login session, the active primary desktop, other active desktops, and online desktops. Equal-priority desktops use a stable display order, also used when systemd/logind metadata is unavailable. Inaccessible sessions and bare Xvfb displays without a window manager are excluded from existing-desktop selection.

Reusing a desktop does not require Xvfb. Exiting CrossDesk does not terminate that desktop or its applications. A locked session initially shows the system lock screen; unlock it with that user's system password.

Discovery combines the current user's login-session metadata with their X11 sockets and verifies a live window manager. It works without systemd/logind as well. It respects `XAUTHORITY` or Xlib's default location when unset, and can try the user's GDM authority file. Other users' desktops and login greeters are not automatically selected.

`--headless` explicitly requests automatic selection, for example when the shell has stale Wayland environment variables. The display override is retained only for advanced use and debugging:

```bash
crossdesk --headless-display :10  # Example display, not needed for normal startup.
```

The override fails if the specified desktop is inaccessible or has no window manager; it never substitutes a blank Xvfb.

Do not add `--headless-size` or `--headless-session` to reuse an existing desktop: those options create a separate Xvfb. The existing display server controls its resolution.

## Terminal console

For scripts, run `crossdesk --device-status` or `crossdesk --device-help` directly in a shell. Use a separate terminal with the same user and executable as the running host. Linux and Windows share the same [device commands, JSON output and exit codes](COMMAND_LINE.md#windows-和-linux-被控端设备管理).

Headless mode keeps routine logs in files and displays the device ID, connection password, online status and command results in the terminal. SSH launches without a graphical environment enable this automatically; to request it explicitly:

```bash
xmake r crossdesk --headless
```

Enter commands in that terminal while CrossDesk is running:

| Command | Action |
| --- | --- |
| `status` | Show the device ID, current password and connection state |
| `settings` | Open the numbered settings menu; `back` returns |
| `settings show` | Show settings without entering the menu |
| `settings set KEY VALUE` | Change a setting directly |
| `password` | Prompt for a new password; six ASCII letters or digits, or `cancel` |
| `password Ab12Cd` | Submit a password directly (example only) |
| `random` | Generate and submit a random password |
| `help` | Print command help |
| `quit` | Exit CrossDesk, preserving a reused desktop |

The menu shares the GUI's `config.ini`. Each valid change is saved immediately. Use `cancel` to discard the value being edited. Console status, menus, password prompts and help use the selected interface language. All languages use the same commands.

Choose `h264`, `h265`, or `av1`. The default, `h265`, prefers H.265 when both peers support hardware HEVC and falls back to H.264 otherwise. Select `h264` to use H.264 exclusively. Upgrading maps the combined H.264/H.265 setting to `h265` and preserves AV1. Existing commands using `h264/h265` still select `h265`.

After H.265 negotiation, Windows, macOS and Linux hosts can switch to Kvazaar if hardware encoding fails to start or stops working. The stream continues with an H.265 keyframe.

Linux checks VA-API first for H.264 and H.265 encoding and decoding. CUDA builds then try NVENC or NVDEC. H.264 can fall back to OpenH264. An encoding error or a one-second frame timeout disables VA-API encoding until you reconnect.

CUDA-enabled Linux x86-64 builds probe NVENC and NVDEC independently for AV1. SVT-AV1 handles encoding and dav1d handles decoding when the corresponding hardware is unavailable. There is no separate hardware acceleration switch, and the legacy `hardware_video_codec` setting is removed automatically.

| Key | Values / format | When applied |
| --- | --- | --- |
| `language` | `system` / `zh-CN` / `en-US` / `ru-RU` / `zh-Hant` / `ja` / `ko` / `de` / `fr` / `es` / `pt-BR` / `tr` / `he` / `vi` / `ar` | Applies immediately to the console and GUI and persists after restart |
| `codec` | `h264` / `h265` / `av1` | Reconnect after saving |
| `turn` | `off` / `auto` / `udp` / `tcp` / `relay` | Applies to the next connection. `udp` and `tcp` force the specified relay protocol. `relay` uses only relays provided by the server. |
| `network_proxy` | `http://proxy:8080`, `socks5://proxy:1080`, `system`, or `off` | Routes ID signaling and the TCP relay for remote sessions through the selected proxy |
| `signaling_proxy` | An HTTP proxy such as `proxy.example:8080`, or `off` for direct access | Reconnects to the ID server through the selected route |
| `server_host` | Hostname, IP, or HTTPS/WSS signaling URL, with optional path and explicit port | Set while using the public service. Use `server use` for a complete address when switching between hosts. |
| `server_port` | `1`–`65535` | Same as server host |
| `self_hosted` | `on` / `off` | Configure host/port first, then enable; reconnect |
| `privacy` | `on` / `off` | Off by default. Enable it to turn on the privacy screen on subsequent connections. |
| `lock_on_disconnect` | `on` / `off` | Off by default. When enabled, CrossDesk requests a desktop lock after the last controller disconnects. The desktop session must support locking. |
| `file_path` | Existing writable absolute directory, or `default` | Subsequent received files; spaces need no extra quotes |
| `autostart` | `on` / `off` | Next graphical desktop login, not a system boot service |
| `daemon` | `on` / `off` | Next normal-mode start; the headless console remains in the foreground |
| `keep_awake` | `off` / `ac` / `always` | Prevent idle sleep with no remote connections. Defaults to `off`. Choose `ac` for external power only or `always` to include battery power. The display can still turn off. |

Example commands inside the running console:

```text
settings
1
en-US
back
settings set codec av1
settings set file_path /home/user/Received Files
```

Use `server list` to list saved servers, `server use rd.example.com:443/team` to save and select one, or `server use public` to return to the public service. Check progress with `server status` or cancel with `server cancel`. See [upgrading a self-hosted device](SELF_HOSTING_EN.md#upgrading-a-self-hosted-device) for legacy ID confirmation.

Connection settings cannot change while a remote session is connected/connecting or a password change is unresolved. Switching signaling servers may change the device identity; use `status` after reconnection. Quality/frame rate are controlled by the viewer, and headless Linux capture uses X11; those options are not additional mutable global settings.

Password changes require a signaling connection. The console reports submission, server confirmation and reconnection, using the GUI's existing persistence and timeout recovery flow. Invalid input, offline changes and pending requests produce concise messages. A password change reconnects the host.

The console prints the CrossDesk log path at startup. Look in `crossdesk.log` for startup and desktop selection, and in `minirtc.log` for transport diagnostics. Each log rotates at 5 MiB, keeps up to three backups and reuses the same files across restarts. The interactive console displays the device ID and password directly. Noninteractive output hides the plaintext password, and a background service continues running when standard input closes.

The interactive console stays in the foreground regardless of the built-in daemon setting. Exit any older instance and start the new build to use these commands.

## Create a separate virtual desktop

The standard Debian/Ubuntu package, `crossdesk`, does not depend on Xvfb or Xfce; reusing an existing desktop needs neither. For a complete independent desktop, choose `crossdesk-virtual-desktop-xfce`. It contains the same CrossDesk application and requires Xvfb, Xfce and D-Bus session tools through `Depends`, so APT installs them even with `--no-install-recommends`. These components come from the system repositories; the package is not a complete offline desktop environment.

Install only one package. Exit CrossDesk, use `sudo apt install ./chosen-package.deb` (or `sudo pacman -U ./chosen-package.pkg.tar.zst` on Arch Linux) to upgrade or switch variants, then restart the app; user settings are preserved. Installation and switching do not start a virtual session, change the default desktop or remove previously installed Xfce components. Update downloads retain the installed package type. If its download is missing or incomplete, the app opens the Releases list instead of selecting another package type.

For a host without a desktop session, or to start an independent Xfce session (the virtual desktop package already supplies the dependencies; standard-package and source-build users install them as needed):

```bash
sudo apt install xvfb xfce4 dbus
crossdesk --headless-size 1920x1080 --headless-session startxfce4
```

With **Video settings → Resolution → Match window**, CrossDesk can temporarily resize its private Xvfb desktop to the video area. `--headless-size` sets both the initial size and the upper limit. For example, with a 1920×1080 limit, a 1366×758 video area matches exactly and a 2160×1440 area scales down to 1620×1080. The desktop returns to its original resolution when the last controller disconnects.

The default size is 1920×1080. Dimensions must be even, between 320 and 8192. `--headless-session` accepts an executable name or path and runs it under a private `dbus-run-session`. Use an executable script ending in `exec` if arguments are required.

For capture debugging, explicitly request a bare display:

```bash
sudo apt install xvfb
crossdesk --headless-session none
```

Bare Xvfb only provides a screen. It has no Dock, panel or existing application windows. Specifying only `--headless-size` also creates a bare display and records a diagnostic in the log. This explains a screen that shows CrossDesk against a black background.

## Selection and limits

- Ordinary graphical launches retain the supplied X11 or Wayland session. X11 root capture works without active RandR outputs or a RandR extension.
- `--headless`, or startup without an accessible X11 display or advertised Wayland session, automatically selects an existing desktop before falling back to Xvfb. Bare Xvfb fallback explicitly reports that it has no desktop environment or existing apps.
- `--headless-display` cannot be combined with `--headless-size` or `--headless-session`.
- `--no-headless` disables automatic discovery/fallback; `--headless-help` prints usage.
- Applications are not migrated between sessions. Creating Xvfb cannot recover applications from an unavailable graphical session.

## Run as a service

When creating a private display, the foreground supervisor owns Xvfb, the optional desktop session and CrossDesk. Application exit, SIGINT/SIGTERM/SIGHUP, or a monitored process exiting tears down that session's child processes and temporary authorization file. Xvfb allocates an unused display number, disables TCP listening and requires a random authentication cookie. The authority file is private to the current user. Startup diagnostic logs record `DISPLAY` and `XAUTHORITY`; use them from a terminal as the same user to launch additional applications on the virtual desktop.

Example `~/.config/systemd/user/crossdesk-headless.service` (adjust the executable path):

```ini
[Unit]
Description=CrossDesk virtual desktop

[Service]
Type=simple
ExecStart=/usr/bin/crossdesk --headless-size 1920x1080 --headless-session startxfce4
Restart=on-failure
RestartSec=5
KillMode=mixed
TimeoutStopSec=15

[Install]
WantedBy=default.target
```

```bash
systemctl --user daemon-reload
systemctl --user enable --now crossdesk-headless.service
journalctl --user -u crossdesk-headless.service -f
```

To reuse an existing desktop instead, set `ExecStart=/usr/bin/crossdesk`; discovery and selection are automatic, but a graphical session must already be logged in. An administrator can enable a user service before login with `sudo loginctl enable-linger USERNAME`. The built-in daemon setting is bypassed when creating a private Xvfb; systemd can restart the whole session. Save work before stopping the service, which also closes applications on the virtual desktop.

## Runtime limitations

The GUI uses software rendering and capture uses X11 → NV12. Video encoding follows the configured codec and available encoders. Audio requires an available user audio service; Xvfb does not provide a sound device. This implementation targets Linux. For Windows hosts without monitors, see the [FAQ](FAQ.md).
