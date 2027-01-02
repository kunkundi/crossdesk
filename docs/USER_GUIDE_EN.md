# CrossDesk user guide

[Project overview](../README.md) · [中文](USER_GUIDE.md)

Start with [download and installation](../README.md#download). This guide covers connections and everyday controls. Some new features may not be included in released packages; check the notes for your version.

[Installation and permissions](#installation) · [Quick start](#quick-start) · [Direct IP](#lan-direct) · [Trusted devices](#trusted-devices) · [DeskHub](#deskhub) · [Session controls](#session) · [Settings and updates](#settings) · [Mobile touch controls](#mobile-input) · [iOS](#ios) · [Android](#android) · [HarmonyOS](#harmonyos) · [Wake on LAN](#wake-on-lan) · [Windows unattended access](#windows-service) · [Self-hosting](#self-hosting)

<a id="installation"></a>

## Installation details and permissions

Windows Setup prepares [Virtual Display Driver (VDD)](https://github.com/VirtualDrivers/Virtual-Display-Driver) and standard VB-CABLE, reusing compatible drivers already on the host. VDD requires x64 or ARM64 Windows. CrossDesk uses VDD 24.12.24 on Windows 10 and 26.12.3 on Windows 11. Disconnect remote sessions before upgrading a Windows 10 host. If another application shares the newer driver, CrossDesk leaves it in place. In the portable edition, connecting to a headless host or enabling **Turn off physical displays** may require someone at the host to approve driver installation or grant administrator privileges.

**During silent installation with WinGet or `/S`**, if Windows needs approval for the VDD publisher, Setup logs a warning and registers the service without installing VDD. For headless access, open an administrator terminal on the host, go to the installation folder and run `.\CrossDesk.exe --install-display-driver`. Check the publisher and choose **Install**. Clear **Always trust** to approve only this installation. For managed deployments, administrators can [approve the signing certificate](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/trusted-publishers-certificate-store) in advance. CrossDesk does not import certificates.

**Match window** uses a virtual display only when it can do so without installing a driver or requesting administrator privileges. If the host cannot enable VDD, the controller displays a notice and selects a resolution supported by the physical display. You may see black bars around the video.

Windows may switch the default output to the virtual cable when installing VB-CABLE. CrossDesk tries to restore your previous output. If the driver requires a restart, open CrossDesk under the same account after restarting Windows to complete the check. If you ran the installer with a different administrator account, check the output for your usual account manually.

**No local sound after installation or an update?** Open Windows **Settings → System → Sound → Output**. If the output switched to `CABLE Input` or `CABLE In 16ch`, select your usual headphones or speakers. If only calls are silent, open **More sound settings → Playback**, right-click the device and select **Set as Default Communication Device**.

Linux provides two standalone packages per architecture. **Choose one**:

| Package | Intended use |
| --- | --- |
| `crossdesk-linux-<arch>-<version>.deb` (recommended) | Computers with an existing desktop; does not install Xfce or Xvfb |
| `crossdesk-virtual-desktop-xfce-linux-<arch>-<version>.deb` | Servers needing an independent desktop; APT additionally installs **Xfce, Xvfb and D-Bus session tools** |

To install the standard package, replace the example filename with your download (use arm64 for that architecture):

```bash
sudo apt install "./crossdesk-linux-amd64-<version>.deb"
```

For the virtual desktop package, install this file instead:

```bash
sudo apt install "./crossdesk-virtual-desktop-xfce-linux-amd64-<version>.deb"
```

Both contain the same complete application, replace each other and preserve user settings. The standard package can also create virtual desktops after you install the optional dependencies. Installing the virtual desktop package does not start a session or change the default desktop; see [Linux headless operation](HEADLESS_EN.md) to start one. The app's update download button selects the installed package type. Upgrading an existing installation does not automatically remove previously installed Xfce components.

**Linux Wayland permissions** are managed by the host desktop portal. When CrossDesk starts, follow the system prompts to select and share a screen. After you grant pointer access, CrossDesk requests keyboard permission separately on desktops that support it. If only ScreenCast is available or pointer access is withheld, the session is view-only. Screen sharing can also include approved touch input.

The desktop may display a sharing indicator immediately. CrossDesk keeps the approved session open and starts reading frames when a controller connects. If you cancel sharing at startup or stop it from the desktop, the system may ask again on the next connection.

On supported desktops, CrossDesk **remembers screen sharing and keyboard permissions by default** and tries to restore them after a restart. Options you turned off stay off after an upgrade. On the host, open **Settings → General → Wayland** to turn off either switch or select **Forget all**. Changes take effect immediately without ending the current session. Disconnect all controllers before turning a switch back on.

Restoring permissions requires a working user keyring (libsecret) and a portal that supports [RemoteDesktop v2 or later](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.RemoteDesktop.html#session-persistence) for remote control or standalone [ScreenCast v4 or later](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html#session-persistence) for viewing. The desktop may ask for approval again if the keyring is locked or the permission cannot be restored.

On older portals without restoration support, CrossDesk keeps the approved sharing session open after the last controller disconnects so you can reconnect. To end sharing immediately, use the desktop’s stop-sharing control or quit CrossDesk. The next session will require approval again. Connection passwords and trusted device checks still apply.

**NVIDIA hardware acceleration on Linux:** the NVIDIA codec paths in the prebuilt amd64 packages require compatible hardware, drivers and their runtime libraries (`libcuda.so.1`, `libnvidia-encode.so.1` and `libnvcuvid.so.1`), not the full `nvidia-cuda-toolkit` development toolchain. Install matching driver runtimes through your distribution or GPU vendor; package names vary by distribution and driver version. New packages no longer recommend CUDA Toolkit, but do not automatically remove previously installed components.

**First launch on macOS:** follow the app prompts to grant **Screen Recording** (called **Screen & System Audio Recording** on newer systems) and **Accessibility** under **System Settings → Privacy & Security**. Reopen the app if prompted. These permissions allow desktop capture and remote keyboard/mouse input respectively.

To check permission status in CrossDesk, open **Settings → General → Privacy → Manage system permissions**. If the screen stays black or remote input stops working after an upgrade, see [macOS permission repair](FAQ.md#repair-macos-permissions).

The same dialog shows whether the built-in virtual microphone is installed on the host Mac. [Set up the microphone on macOS](#macos-virtual-microphone)

<a id="quick-start"></a>

## Quick start

### Connect from another computer by device ID

1. **Prepare the host.** Install and run CrossDesk on the computer to control and select ID mode. Wait for the bottom status bar to show that the server is connected. Share the **Local ID** and **Password** shown under **Local Desktop** with the controller.
2. **Enter the remote ID.** On the controlling computer, enter the host's **9-digit ID** in **Remote Desktop → Remote ID**, then click **Connect**.
3. **Verify the password.** Enter the host's current connection password when prompted and confirm. Select **Remember password** if you want to save it.
4. **View recent connections.** Use the buttons beside **Recent Connections** to switch between outgoing and incoming connections. The outgoing list opens by default and lets you reconnect, rename devices, edit groups, or remove records. The incoming list shows who connected to this computer and when. Each card shows the controller’s ID or, for direct IP connections, the source IP address. A new connection from the same source updates its card. Use **…** to rename or delete the record.

The eye button shows or hides the local password, the refresh button generates a new random password, and the pencil button lets you edit it. Passwords use **6 ASCII letters or digits**. Stay connected to the server when editing or refreshing a password. Wait for the change to succeed and the client to reconnect, then copy the current password. Controllers that saved the old password must enter it again.

The desktop controller saves remembered connection passwords in the current user’s system credential store. After an upgrade, opening a server’s recent connections migrates its saved passwords one device at a time. CrossDesk removes the old ciphertext after reading back and verifying the stored password. If the store is unavailable, it keeps the old record and retries when history is loaded again. An older client may ask for the password again after a downgrade. Saving a lock-screen password requires a separate choice in the unlock dialog.

On macOS, CrossDesk prepares a shared Keychain item named `CrossDesk Saved Passwords` the first time you open the main window. If macOS requests access, choose **Always Allow** to reuse that approval when saving connection or lock-screen passwords and adding devices. When CrossDesk starts in the menu bar, it waits until you open the main window. A change in the app’s signing identity can prompt macOS to request access again.

Connection passwords cached by older releases migrate directly into the shared item. If you used a development build with per-device Keychain items, CrossDesk also migrates readable connection passwords for the current server on first opening the window. It keeps individually protected items until you manually connect to that device, when macOS can request access.

To update a password remembered on the controller, open **…** on the device’s outgoing recent connection card and choose **Edit connection password** or **Edit lock-screen password**. If the remote system account is not yet linked, confirm the password on the next locked connection. Select **Sign in automatically next time** to link the account after a successful unlock.

<a id="lan-direct"></a>

### Connect directly over LAN

The regular Windows, macOS, and Linux desktop clients can initiate and accept direct IP sessions. Android, iOS, and HarmonyOS phones and tablets can initiate them. The controller and desktop host need mutually reachable IPv4 or IPv6 addresses. A signaling server connection is optional.

**From a phone or tablet.** Enable direct IP on the computer and copy its displayed address. Paste it into **Device ID, IP or hostname** on the mobile home screen, tap **Connect**, and enter the computer’s **Direct IP password**. On iOS, allow Local Network access when prompted.

1. **Choose a connection mode.** In **Settings → General → Network**, select **IP direct only** or **ID and direct IP**. In dual mode, use the top-left button to open the Direct IP view.
2. **Get the host address.** Read **Local IP / Port** on the host. The copy button copies the full `IP:port`. If several addresses are available, choose one reachable from the controller.
3. **Connect and verify.** Enter an address such as `192.168.1.20:52888` or `[2001:db8::20]:52888` under **Remote IP or hostname**, click **Connect**, and enter the host's six-character password for this mode. Omitting the port uses **52888**. You can also enter a hostname such as `home.example.net` or `home.example.net:55001`. An IPv6-only DDNS name needs an AAAA record and reachable TCP negotiation and UDP media paths. On the same LAN, enter a name advertised by the host, such as `mini.local`. Windows and Linux desktop controllers can also look up these names using multicast DNS.
4. **Save and reconnect.** Select **Remember password** in the password dialog if needed. Desktop clients show separate recent connections for ID and IP modes. Device records are kept even without a saved password; you will be prompted next time. Cards let you reconnect, rename devices, or remove records.

For hostname connections, recent entries retain the hostname and port and bind a saved password to the host’s TLS public key. If the address changes, reconnect through the same entry. If the key changes, verify the fingerprints before entering the password again. On the host, run `openssl x509 -in certificate.pem -noout -pubkey | openssl pkey -pubin -outform DER | openssl dgst -sha256` in the direct connection configuration directory to verify the fingerprint.

<p align="center">
  <img src="images/desktop-lan-password-en.png" width="720" alt="Direct IP password dialog with Remember password and demonstration LAN devices in the background" />
</p>

**Addresses and ports:** use **Switch IP** to choose the displayed address and **Edit port** to change its port. By default all interfaces share one port. When **Listen on all IP interfaces** is disabled, the app listens on available physical-interface IPv4 and IPv6 addresses simultaneously and saves a separate port for each IP. Selecting a displayed address keeps the others listening. The first port assignment for an IP tries **52888**; if busy, it allocates and saves an available port. A conflict on an already saved port is reported and requires a manual change. Valid ports are **1–65535**; failed changes preserve the previous settings. Connect using the actual port displayed on the host. The LAN firewall must allow CrossDesk's TCP negotiation connection and UDP remote-control traffic.

**Hosting a desktop in Docker bridge mode.** Start CrossDesk in the container with `MINIRTC_DIRECT_UDP_PORT_RANGE=47570-47601`. If the desktop shows TCP port `52888`, publish `-p 21118:52888/tcp -p 47570-47601:47570-47601/udp` and connect to `HOST_IP:21118`. Allow the controller through the firewall on those ports and use builds with Docker address translation support on both ends.

The UDP range includes both endpoints. Publish each UDP port under the same number on the host. A single port is also valid and can be reused once the previous session releases it. Reserve multiple UDP ports for concurrent sessions or rapid reconnects. With the variable unset, the OS assigns ports dynamically. An invalid setting or an exhausted range causes the incoming direct session to fail.

**Listen on all interfaces:** enabled by default, this shares one port across Ethernet, Wi-Fi, VPN, and virtual interfaces. Editing any displayed address’s port changes the shared port. Turning it off restores separate physical-interface ports. Save to apply changes. Use the actual displayed address, not `0.0.0.0` or `::`. Both VPN ends must allow TCP and UDP; loopback remote control and automatic public NAT traversal are not supported.

**IPv6 addresses:** use `2001:db8::20` with the default port, or `[2001:db8::20]:52888` with an explicit port. Link-local addresses need the controller’s interface zone, for example `[fe80::1234%14]:52888` or a supported name such as `%en0`. Replace a copied host zone with the controller’s interface index or name for that network.

**Passwords:** direct IP has its own **six-character, case-sensitive ASCII letter/digit password**. A missing password is generated automatically. Use the eye, refresh, and pencil buttons to show/hide, randomly generate, or customize it. A successful change applies immediately without restarting or connecting to a server. Controllers that saved the old password must enter the new one.

**ID connections only** closes IP sessions and releases their listening ports. Switching back to **ID and direct IP** restores the saved IP password and ports. In dual mode the top-left button selects the connection view.

**IP direct only** closes active ID sessions and stops public and self-hosted ID signaling. IP sessions keep using the direct password and the configured trusted-device policy. Choose another mode to resume ID access.

- On **Windows**, to reach an offline PC before sign-in, select **IP direct only**, enable **Auto Start** in the installed Release client and save. Use the host’s LAN address, port and direct IP password. The persistent host accepts connections before the desktop client starts. Wait for the main window to confirm the mode when changing an existing host.
- **Linux:** The graphical desktop watchdog restarts the same profile and preserves the setting. Linux headless mode exits with that profile rather than falling back to ID. A different user or separate XDG profile has its own settings.
- **This is not a network firewall.** ID password changes, device presence, and announcements require signaling and are unavailable in IP-only mode. IP passwords and trusted-device authentication still work locally. Independent app update checks and links can still use the network.

### Connect from a browser

1. Keep CrossDesk running and connected to the server on the host computer.
2. Open the [Web Client](https://web.crossdesk.cn/), enter the **Remote Device ID** and **Password**, and click **Connect**.
3. Use the page's display, mouse-mode, and keyboard controls during the session. Phone and tablet browsers can also connect.

To remap a physical key, open **Key mapping (按键映射)** in the floating menu. Choose **Add key remapping (添加替代规则)**, select the local and remote keys, then save. The browser remembers settings for each remote device. System or browser shortcuts may intercept some keys.

For self-hosting, connect both sides to the same service. Browser deployment is documented in [CrossDesk Web Client](https://github.com/kunkundi/crossdesk-web-client).

<p align="center">
  <img src="images/web-client.png" width="800" alt="Web client connection page (Chinese)" />
</p>

<a id="deskhub"></a>

## DeskHub: view and control multiple devices

Click **DeskHub** at the top left of the main window to open a separate window. The connection window remains available for ordinary remote sessions and global settings. DeskHub saves its device membership, groups, order, and window layout; connections must be started manually after relaunching.

1. **Add devices.** Choose **Add → Add by device ID**, enter an ID, password, and optional group, then click **Add and connect**. Credentials are saved only when you select **Remember password**. For a direct connection, choose **Add → Add by IP**, enter an IP address or hostname with an optional port, and use the remote computer’s direct IP password. Alternatively, choose **Add from recent** and import multiple records; use **Select → Connect** to connect after importing.
2. **Arrange the view.** Switch from **All devices** to a group, drag grid dividers to resize all previews, or drag a device onto another to swap positions. **Compact** hides device names and management controls; fullscreen provides more viewing space. Changing pages keeps connections open.
3. **Enlarge and control.** Click a preview to open a read-only enlarged view. Switch devices with the thumbnails above it, and drag the divider to resize the two areas. Click **Control** to send keyboard and mouse input. When controlling one device, switching to another app pauses input. Return to DeskHub to resume. Click **Release**, use the release shortcut (**Ctrl / ⌘ + Shift + Esc** by default), or switch devices to end control.
4. **Apply batch actions.** Click **Select**, choose devices or **Select all**, and connect, disconnect with **Close**, or use **More** to mute / unmute or send a file. **Select all** includes every page in the current group; switching groups clears the selection.

The grid, thumbnails and enlarged read-only view show each computer’s pointer. When you take control, the pointer in the enlarged view follows your mouse. Release control to follow the remote mouse again.

<p align="center">
  <img src="images/desktop-deskhub-focus-en.png" width="960" alt="DeskHub enlarged view with thumbnails above the main preview and View only status, Group control, and Control buttons; screens are illustrative" />
</p>

**Copy files and folders.** Enable clipboard sync on both computers and take control of one device. Copy files or folders locally, return to DeskHub, and paste in the remote file manager. Read-only previews and group control do not receive locally copied files.

**Group control.** Click **Group control** in the enlarged view to mirror input from the current device to **all connected devices**, including other groups, pages, and connections not displayed in the wall. The scope is independent of the batch selection. Devices receive the same coordinates and keys without additional scaling for different screen sizes. Releasing control or switching to another app ends group control.

DeskHub connections are muted by default. Enable sound with **Select → More → Unmute**. The bottom **Network** button shows direct / relay mode, encryption, receive/send rates, video latency, packet loss, resolution, and frame rate for all connected devices. For the full single-session toolbar, including display switching and privacy screens, click a connected device under **Recent Connections** in the main window to open its separate session window.

**When you close DeskHub, separate remote control windows stay connected, even when minimized.** Devices viewed only in DeskHub disconnect across all groups and pages, regardless of selection. Minimize DeskHub to keep all connections open. See the [DeskHub guide](deskhub.md) (Chinese) for further controls, preview behavior, and compatibility details.

<a id="session"></a>

## Session controls

Each connection opens its own control window. The first connection uses the default window size. Reconnecting restores the last windowed size for that device. You can view multiple devices at once. Focus a window to direct keyboard and mouse input to that device. Closing a control window disconnects that device and leaves the other connections running. If DeskHub is using the device, its preview stays connected. Expand the control bar if it is collapsed, and hover over icons to see their tooltips.

| Control | Action |
| --- | --- |
| Display tabs in the title bar | Select a tab to switch monitors. With multiple tabs in the main window, press `Ctrl+Tab` for the next tab or `Ctrl+Shift+Tab` for the previous one. Both wrap around and work in view-only mode. With a single tab, normal key forwarding applies. Use its detach button to move that monitor to a separate window. At least one monitor stays in the main window. Close a detached window to return its tab. Click, drag, scroll or type in the detached window to control that monitor. View-only mode applies to all windows in the session. |
| View only | Select **View only** in the Remote desktop panel before connecting, or click the play icon at the bottom center of a recent device card. The folder on the left opens file transfers. The arrow on the right connects to the device. The session starts with keyboard and mouse input disabled. Click the monitor with an eye in the session toolbar to switch modes. You can still listen to audio, switch monitors and adjust video quality. |
| Windows shortcuts | Click the Windows icon to open the menu. Select `Ctrl+Alt+Del` to open the remote security screen (requires CrossDesk Service on the host), `Win+L` to lock the host, or `Win` to toggle its Start menu. Pressing `Ctrl+Alt+Del` on a Windows controller's physical keyboard opens its local security screen. |
| Speaker | Play / mute remote audio |
| Microphone | Send the controller's default microphone to a host application. See [Microphone forwarding](#microphone-forwarding). |
| Folder | Open the dual-pane file browser and transfer files or folders between local and remote directories |
| Cursor mode | Click the pointer icon on the control bar to choose **Local cursor**, **Remote cursor**, or **Hide cursor**. Press `Ctrl+Alt+C` (`Control+Option+C` on macOS) to cycle through them. If a game draws its own cursor, choose **Hide cursor** and leave game mode off. Your local pointer returns over the toolbar, the black bars, and outside the window. |
| Game mode | Click the gamepad to enable game mode. Click it again to cancel. When you move the pointer into the remote view, the toolbar collapses and you can turn continuously. The default exit shortcut is **Control+Option+Return** (macOS) or **Ctrl+Alt+Enter** (Windows and Linux) on your local keyboard. Switching windows also exits game mode. Available when the host supports relative mouse input. |
| Key mapping | Click the keyboard icon between Clipboard and Video settings to choose a layout or remap individual keys |
| Video settings | Adjust video quality, capture frame rate, remote display resolution, DPI scaling, and video preference |
| Network statistics | Inspect traffic, packet loss, frame rate, resolution, direct / relay mode, encryption status, the remote encoder, and the local decoder |
| Privacy screen | Enable or disable the host's privacy screen; hover to see its status and available actions |
| Fullscreen | By default, toggle the current session window with `Globe+F` on macOS or `Ctrl+Alt+F` on Windows and Linux, including in view-only mode. With the default Windows shortcut, Ctrl and Alt are forwarded normally and F is handled locally. |
| Disconnect | Click **×** on the control bar to check or clear **Lock remote device**. Closing a regular session window uses that device’s saved choice without asking again. When locking is selected and available, CrossDesk disconnects as soon as the host reports that it is already locked or accepts the lock request. If the request fails or times out, the session stays connected so you can lock the device manually before disconnecting. |

On Windows hosts, the taskbar touch keyboard works in privacy mode. Physical keyboard and mouse input stays blocked. Other apps on the host can also send simulated keystrokes. If local unlocking is allowed, simulating the configured shortcut can also turn off the privacy screen.

The desktop controller remembers **Cursor mode**, **Privacy screen**, **Speaker**, **Fullscreen**, and **Lock remote device** choices for each device. Reconnecting restores the cursor mode, audio, and fullscreen in the main session window. The controller saves your privacy screen choice after the host confirms it. If you left it on, the controller requests it again once video arrives and the host reports support. View-only sessions and DeskHub previews skip this request. Turning privacy off in the toolbar still allows the host to enable it automatically on a new connection.

**Customize local shortcuts**

Press **Ctrl+Alt+H** (**Control+Option+H** on macOS) in the main remote desktop window to minimize it and stay connected. Press the same keys in another app to return to that session. This also works in view-only mode. Restoring the window manually from the taskbar or Dock releases the global shortcut. Detached displays and DeskHub do not use this shortcut.

If another app already uses the combination, choose a different one in Settings. Wayland desktops need global shortcut support and may ask you to confirm the keys for restoring the window.

Open **☰ → Settings → Shortcuts** on the desktop. To change the cursor shortcut, click the key combination next to **Remote Desktop → Cycle cursor mode**. Use the switch beside each action to turn its shortcut off or back on. Turning it off keeps the binding and lets you reuse the keys for another action. If the keys are already in use, change one of the bindings before turning the shortcut back on. Click **Save** to apply changes.

Click a binding and press the new keys to change it. While recording, press `Esc` alone to cancel the edit or Backspace (`⌫` on Mac) to clear the binding. **Reset** restores all default bindings and switch states. **Cancel** discards unsaved changes.

Use `F1–F12` alone or combine modifiers with a function key, letter, digit, Space, Enter, `Tab`, or `Esc`. Shortcuts use local keys and apply across sessions. Avoid shortcuts reserved by the operating system or needed by remote applications.

On the host computer, open **Settings → Shortcuts → Host → Disable privacy screen** to record and save a new shortcut. The default is `Ctrl+Alt+Shift+F12` on Windows and Linux X11, or `Control+Option+Shift+Esc` on macOS. The shortcut works only when **Allow privacy screen unlock while controlled** is on and the shortcut is assigned and enabled.

**Physical keyboards and local shortcuts.** Click the remote picture and keep the session window in front. While capture is active, Windows, macOS with Accessibility permission, and HarmonyOS PCs with keyboard interception permission can intercept and forward standard F1–F12 keys, navigation keys, and shortcuts delivered to the app. If the top row on a Mac controls brightness or volume, hold Fn or Globe to send a standard function key. CrossDesk does not grab the keyboard on X11. On Wayland it receives only keys delivered to the window. Super and Alt+Tab may still act on the local Linux desktop.

On macOS, fullscreen moves the session into its own Space. Swipe left or right with three fingers on the trackpad to switch between that Space and the desktop.

**Settings → General → Interface → Immersive fullscreen** is on by default. The local menu bar and Dock stay hidden. The session toolbar starts in the top-left corner. Drag the CrossDesk logo to move it. The toolbar keeps its docked position when you enter or exit fullscreen. You can switch monitors with the keyboard in fullscreen. To detach a display, leave immersive fullscreen and use the display tabs in the title bar. To use Split View alongside a local app, turn off immersive fullscreen and save. If the session is already fullscreen, exit fullscreen first, then choose Split View from the green window button. The menu bar and Dock return to their usual behavior the next time the session enters fullscreen.

Turning on **View only** releases held keys and mouse buttons, stops microphone forwarding and pauses clipboard sync for this connection. Resume control to turn the microphone back on, start a file transfer or change the remote display resolution or DPI scaling.

When a controller connects, the host shows **Controlled** and the number of connected devices to the left of the **☰** menu in the upper-right corner of the main window. Select **Controlled** to open a dropdown listing the controllers. From there you can send a file or disconnect a session. Click outside the dropdown or press Esc to close it.

Desktop clients sync copied text, images, and files in both directions by default. Text and screenshots sync silently. Only incoming files and folders trigger transfer notifications. **Settings → General → Privacy → Clipboard sync** controls clipboard access for all connections on this computer. When it is on, use the session toolbar to turn sync on or off for the current device. CrossDesk remembers this choice when you reconnect. Turning sync off for a device revokes its outstanding image and file offers. Turn it back on to share the next copy without reconnecting. Configure the receiving directory under **Settings → General → File Save Path**. Closing the main window hides it and keeps the app running; use the system tray or menu-bar exit command to quit completely.

To **paste a screenshot**, update the desktop app on both computers to a version that supports image clipboard sync on Windows, macOS, or Linux. Copy a screenshot to the clipboard on one computer. On the other, press `Ctrl+V` (`⌘V` on macOS) in an app that accepts images. You can skip saving the screenshot to a file. CrossDesk shares the image details first and transfers the PNG when you paste or an app reads the image. Clipboard managers can also trigger a download. Pasting images on Linux works without FUSE. PNG files copied in a file manager still transfer as files.

Windows, macOS, and Linux desktop clients support bidirectional file copy and paste when both ends use a version with on-demand pasting. Copy files in the system file manager and return to the current remote session to synchronize the file list only. The transfer starts when you paste on the other computer, using the context menu or `Ctrl+V` on Windows/Linux and `⌘V` in macOS Finder. A compact receiving progress card appears on the destination computer, and the original paste continues automatically after downloading; no second paste is needed. You can also copy remotely and paste locally without opening the transfer window.

Update both computers to copy files and folders together. Pasting preserves subfolders and empty folders. Select up to 128 items at once. The expanded list can contain up to 1,024 entries across 32 levels, with up to 60,000 bytes of metadata. File contents do not count toward that limit. Use the dual-pane file browser for larger selections or older peers. Exclude symbolic links and Windows reparse points, including junctions. When pasting on Windows, each relative path in the list must be shorter than 260 UTF-16 code units.

**Paste files into a remote app.** Update both desktop clients, copy one or more files locally, then press `Ctrl+V` on remote Windows or `⌘V` on remote macOS in a chat that accepts file attachments. CrossDesk downloads the files and pastes them into the original window. Switching windows, clicking elsewhere or typing while the files download cancels the automatic paste. Press the shortcut again in the intended window to reuse the downloaded files. Paste folders into File Explorer or Finder. Context menus in apps and pasting remote files into local apps still depend on the clipboard formats the app accepts.

Clipboard transfers copy files without deleting their sources. Cancel the whole batch from the receiving card. The card closes automatically after completion or cancellation. The sender sees no progress window. Keep both CrossDesk apps and the connection running until pasting finishes. A newer clipboard copy invalidates the old file list. CrossDesk normally clears the download cache when the clipboard changes, the session disconnects or the app exits. Some apps read attachments only when you send them, so CrossDesk keeps the last 16 batches pasted into apps for 10 minutes after each paste, even after a clipboard change or disconnect. Quitting CrossDesk clears the cache. Background sessions and DeskHub previews do not receive locally copied files.

Linux receivers support both FUSE 2 and FUSE 3, using the installed runtime and mount helper for on-demand file reads. CrossDesk first tries FUSE 3 (`libfuse3.so.3` or `libfuse3.so.4`), then FUSE 2 (`libfuse.so.2`) if unavailable. The current user still needs access to `/dev/fuse` and permission to mount FUSE filesystems.

The Debian package recommends `fuse3 (>= 3.2) | fuse (>= 2.9)`. Running `sudo apt install ./package.deb` installs available recommendations by default. If you use `dpkg -i` or disable recommendations, make sure the receiver has either version installed before pasting files. In-app upgrades still prevent automatic package removal.

If a manually deployed environment lacks FUSE, or container/system permissions prevent mounting, the receiver suggests checking the FUSE installation and mount permissions. The file transfer window, remote control, text clipboard, and copying files to other devices remain available.

On macOS, paste into a local folder in Finder; existing files are preserved by adding a numbered suffix to conflicting names.

On Windows, the main window and remote control windows use separate taskbar groups, so you can switch to or minimize either window independently. Closing the main window leaves the remote control window and its connections running; reopen the main window from the system tray. The remote control button appears only while the session window is present; use the main window's button to pin the application.

On Linux, the main and remote control windows use different application grouping IDs on X11, XWayland, and native Wayland. Taskbar presentation depends on the desktop environment and its grouping settings. Closing the main window keeps remote connections running; reopen it from the system tray. Use the main application's launcher for pinning.

On macOS, CrossDesk keeps one application icon in the Dock. The main and remote control windows can be switched and minimized independently and do not automatically merge into native window tabs. Closing the main window keeps the Dock icon while another window is visible or minimized, and remote connections continue running. Once all windows are closed, the application remains in the menu bar, where you can reopen the main window.

Windows can encode H.265 in hardware using Media Foundation, AMD AMF or NVIDIA NVENC in CUDA-enabled builds. Macs use VideoToolbox.

Linux builds try VA-API first for H.264 and H.265 by default. Encoding and decoding are checked independently, and neither requires CUDA. If VA-API is unavailable, CUDA-enabled Linux x86-64 builds try NVIDIA codecs. H.264 can also fall back to OpenH264. Linux arm64 supports software AV1 encoding and decoding.

After the peers negotiate H.265, Windows, macOS and Linux hosts can switch to Kvazaar if hardware encoding fails to start or stops working. The controller receives a new H.265 keyframe without reconnecting. On Linux, a one-second VA-API frame timeout also triggers fallback.

Choose **Show network status** on the session toolbar. If **Remote encoder** shows `Kvazaar (H.265)`, the host is using software encoding. This can increase CPU usage and reduce frame rate. CrossDesk checks hardware support again when you reconnect.

**How can I check hardware decoding on a Linux controller?** Choose **Show network status** on the session toolbar and check **Local decoder**. `VA-API (H.264)` and `VA-API (H.265)` indicate hardware decoding through VA-API. `OpenH264 (H.264)` indicates software decoding. If you expected VA-API, check the system VA driver and whether the CrossDesk process has read and write access to the appropriate `/dev/dri/renderD*` node. For GPU selection, see the [Linux build guide](BUILD_EN.md#linux).

Network statistics show the platform and CrossDesk version for both the controller and the host. Capture Method shows how the host captures its screen, such as DXGI or ScreenCaptureKit. **Remote encoder** and **Local decoder** show the codecs actually in use, including software fallback. These details can help diagnose video performance. “—” means the information is unavailable or the host version does not support reporting it.

Turn on the speaker in the controller’s session toolbar to hear the Windows host’s default playback device. To hear apps routed separately to headphones, VB-CABLE, or other devices, enable **Settings → General → Privacy → Capture all audio outputs** on the host and save. This option appears on Windows systems that support capture across devices. Saving also updates active sessions. If capture across devices fails to start, CrossDesk falls back to the default output.

Mixing software can route microphone audio to a playback device. Anyone listening to that output can hear the microphone even when microphone forwarding is off. If you hear unexpected microphone audio, turn off **Capture all audio outputs** and save. If you still hear it, check whether the mixer routes the microphone to the default playback device. To stop listening to all remote audio immediately, turn off the speaker in the controller’s toolbar.

<a id="microphone-forwarding"></a>

### Microphone forwarding

Use your microphone in a call, recording, or browser app on the remote computer. The host needs a Windows, macOS, or Linux desktop version of CrossDesk that supports microphone forwarding. You can also share from an Android, iOS, or HarmonyOS phone or tablet.

1. **On the controller**, connect and click the microphone icon in the session toolbar. On mobile, open the floating session menu and tap **Share microphone**. Allow CrossDesk to use the microphone if prompted. CrossDesk uses the controller’s default audio input.
2. **On the host**, select the system default input in your meeting or recording app. By default, Windows, macOS and Linux hosts switch the system input when CrossDesk first writes shared microphone audio to the virtual device. Connecting alone leaves the input unchanged. Windows switches both the recording and communications defaults. Speak into the controller’s microphone and check the host app’s input meter.
3. **When you reconnect**, the controller remembers your microphone setting for that computer. Sharing is off on the first connection. Once you successfully share audio, the controller will try to resume sharing on the next connection to that computer. The microphone icon lights up when sharing starts. To keep sharing off next time, turn it off before disconnecting.

Disconnecting, switching to view-only mode or moving the mobile app to the background stops sharing without changing your saved choice. To resume sharing in the same session, turn it back on manually. One controller at a time can share a microphone with a host. The speaker button separately controls the audio you hear from the host.

When sharing stops, the sharing controller disconnects or CrossDesk quits normally on the host, CrossDesk restores the previous input if it is still available and the device CrossDesk selected is still the default. This works even if other controllers remain connected. CrossDesk keeps any input you select manually while sharing.

**Want to use the remote microphone in just one app?** On the host, open **Settings → General → Privacy**, turn off **Use the remote microphone as default input** and save. Select the device below in that app. Forwarding continues and the controller’s saved sharing preference stays the same.

If an app does not follow the system default, reopen its audio settings or select the virtual device manually. When the host is also sharing its own microphone, CrossDesk pauses automatic switching to avoid forwarding the incoming sound again.

| Host | Microphone to select in the host app | First-time setup |
| --- | --- | --- |
| macOS | `CrossDesk Microphone` | The CrossDesk installer includes the virtual microphone. |
| Windows | `CABLE Output (VB-Audio Virtual Cable)` | Windows Setup prepares the driver. You can share the microphone as soon as its audio endpoints are ready. The portable edition installs a missing driver on first use. To install ahead of time or retry, open **Settings → General → Privacy → Receive a remote microphone**. If you just removed VB-CABLE, restart before reinstalling. VB-CABLE is donationware from VB-Audio. [Support the author or buy a license](https://vb-audio.com/Cable/). |
| Linux | `CrossDesk-Microphone` | CrossDesk creates the device in the desktop user's audio session when sharing starts. |

<a id="macos-virtual-microphone"></a>

#### Check the virtual microphone on a Mac host

Open macOS **System Settings → Sound → Input** and look for `CrossDesk Microphone`. **When connecting to the same Mac for a test**, keep the physical microphone as the system default input and select `CrossDesk Microphone` only in the recording app.

- **The microphone is not installed.** At startup, CrossDesk opens the System permissions dialog. Click **Install** next to **Built-in virtual microphone** and authorize the installer. You can choose **Later** and return to **Settings → General → Privacy → Manage system permissions** in CrossDesk.
- **CrossDesk shows “Installed,” but Sound → Input does not list the device.** Try restarting the audio service on the host Mac. This briefly interrupts all audio on that Mac, so finish any calls or recordings before running this command in Terminal.

  ```sh
  sudo killall coreaudiod
  ```

  Once the device appears in **Sound → Input**, reopen the recording app and select `CrossDesk Microphone`. If the system still does not list the device, restart the Mac.

#### Select the microphone on a Linux host

The host needs a running PulseAudio or PipeWire-Pulse session. Once sharing starts, use the system default input or select `CrossDesk-Microphone` directly in the host app.

When sharing stops or the controller disconnects, CrossDesk removes the devices it created. If you created the virtual microphone manually using the earlier guide, CrossDesk reuses it and leaves it available.

### Browse directories and transfer files

**Transfer files without opening a remote desktop.** Click the folder on an outgoing card in **Recent connections**, or hover over a device in DeskHub and click its folder. After authentication, the two-pane file window opens directly. Both device ID and direct IP connections support this mode. A standalone file session carries no video, audio, keyboard or mouse input. Both computers need a compatible version. If the other computer needs an update, CrossDesk shows a message and stops the connection.

When you close a standalone file transfer window on either computer, choose **Disconnect** to end the connection immediately and cancel all active and queued transfers. Choose **Cancel** or press Esc to keep transferring. Select **Don’t ask again** and confirm to disconnect automatically the next time you close a standalone file window on this computer. To restore the prompt, turn on **Settings → General → Confirm before closing standalone file transfers**.

If a session is already open, the file window uses it and preserves its video and audio settings. Exit **View only** first. Closing the file window leaves the desktop session and its transfers running.

Place a local folder window beside the main CrossDesk session window. Select one or more files or folders on either side and drag one of the selected items to the other side. Drop **on a folder icon** to copy into that folder, or **on empty space in an open folder** to copy into the current directory. The originals stay in place. Name conflicts create separate copies. To copy from the remote computer, start the drag inside the remote picture and release outside the session window. Press Esc to cancel.

Update both computers for bidirectional dragging. If CrossDesk is running as administrator on Windows, review the remote device and file list before confirming a drop from File Explorer. CrossDesk recognizes Windows File Explorer and the desktop, macOS Finder and the desktop, and single-tab GNOME Files windows on X11 with accessibility enabled. A Linux control window can run on X11 or XWayland. Local destinations for files dragged out of it must also be visible to X11. On macOS, grant CrossDesk Accessibility permission. Reading a Finder window’s current directory may also require Automation permission. On native Wayland or with another file manager, choose the destination in the session toolbar’s dual-pane file browser.

Open the folder button in the session toolbar to view local and remote file lists side by side. Enter a path, go to the parent directory, filter by name, select files or folders, then click **Send to remote** / **Send to local**, or drag between panes. The destination directory must exist; conflicting names are saved under an alternate name. Remote directory browsing requires a compatible host.

**To send files from the host**, open the list of connected controllers in the main window, select a controller and click **Send file**. If the right pane says **Waiting for the controller to open File transfers**, you can select files on the left while you wait. Ask the controller to expand the session toolbar and click the **File transfers** folder button. The controller does not need to choose a receiving folder. Its folders load automatically. With an older controller, click **Refresh controller folders**. Check the destination and click **Send to controller**.

Opening File transfers on the controller lets the host browse the controller’s folders for the rest of that session. When sharing a desktop connection, this access continues after the file window closes. Disconnecting ends that access.

Files in the same direction transfer one at a time. The **Transfers** heading counts individual files even when the list is collapsed. For example, when the first of five files starts uploading, the heading shows **5 files · 1 active · 4 queued**. Click **Expand** beside a batch to see file names, check which files are queued or cancel an individual file.

**Resume after a lost connection.** Both computers must have a desktop version that supports resuming. Keep CrossDesk running on both computers, reconnect to the same device and reopen the dual-pane file browser. Under **Transfers**, expand the batch and click **Resume** beside the file. CrossDesk checks the source and the saved data, then continues from the end of the verified portion. The file appears in the destination folder only after the entire file passes verification.

The receiving computer keeps up to 10 GiB of temporary data across all interrupted transfers for up to one hour after each interruption. If the source changes, the saved data expires or the cache limit is reached, click **Start over** or select the file again. Click **Discard** to give up the saved progress for one file. Cancelling a transfer, restarting either app or using an older version requires a fresh transfer. Only transfers in the dual-pane file browser support resuming.

Each batch shows its overall progress, current speed and estimated time remaining. On a shared desktop connection, the notification in the lower right shows the queued file count, speed and time estimate after you close the file window.

Current speed updates about once a second. CrossDesk estimates time remaining from the bytes transferred, elapsed time and bytes left. It adjusts to sustained changes in speed and keeps the last estimate during brief pauses. The estimate reads `--:--` at startup or after about three seconds without progress, until enough new data arrives.

Click **Clear completed** to remove finished records. Files that can resume, need a restart or are being verified stay in the list. Paths, filenames, and completion states in the image are illustrative.

<p align="center">
  <img src="images/desktop-files-en.png" width="960" alt="File transfer window with local and remote file lists, transfer direction, and task status; all data is illustrative" />
</p>

### Adjust video during a session

After connecting, open **Video settings** (the sliders icon) to change quality (low, medium, or high), target frame rate, and adaptation preference (frame-rate priority, quality priority, or balanced). Hosts with high frame rate support offer **30 / 60 / 120 / 144 FPS**. Older hosts with live video settings offer 30 / 60 FPS. The visible frame rate depends on how often the content changes, both displays’ refresh rates, encoding and decoding performance, and network conditions.

When the Windows primary display supports window matching, CrossDesk remembers your fixed resolution or window matching preference for the original monitor. Temporary Windows display numbers do not change this preference. Headless sessions and separate extended displays keep their own settings.

You can enable **Turn off physical displays** and **Match window** in either order. Both use the same virtual desktop for the primary display. Choosing a fixed resolution during privacy mode stops window matching and resizes the virtual display while the physical displays stay off. Privacy activation fails if CrossDesk cannot verify that physical displays will stay off when an app exits fullscreen.

Turning off privacy keeps the virtual desktop active if the session is still following the window. If you selected a fixed resolution, the physical displays return. When the last controller disconnects, CrossDesk restores the original layout and resolution. A headless session keeps its existing virtual display.

On Windows, a virtual display created by CrossDesk or isolated by **Turn off physical displays** follows the highest interactive frame rate requested by connected controllers. CrossDesk checks the refresh rate again when the resolution changes. If an exact match is unavailable, it selects the lowest supported rate at or above the target, or the highest available rate if all are lower. This adjustment leaves physical and cloned displays unchanged.

The desktop controller remembers the quality, target frame rate, and adaptation preference confirmed by each host. For example, choosing 120 FPS requests that rate again after a reconnect or controller restart. A host that supports only 30 / 60 FPS receives a request for at most 60 FPS.

In Network status, Frame rate shows how many decoded video frames the controller receives each second. Hover over the label or its value to see the target FPS acknowledged by the host. An idle desktop may produce few or no new frames. Use continuously moving content to test high frame rates.

You can use the Back and Forward mouse buttons in remote apps across Windows, macOS, Linux (X11 and Wayland), and HarmonyOS PC. Both devices must support side buttons. The remote app determines what each button does. During DeskHub group control, only hosts that support side buttons receive these events.

Open **Video settings** on the control bar and adjust **Scroll sensitivity** for both axes. If scrolling up and down feels backwards, turn on **Reverse scroll direction** just below the slider. It is off by default and takes effect immediately. Horizontal scrolling stays the same. The controller remembers both settings for each host and applies them on reconnect and during DeskHub group control.

On Windows controllers, **Video settings → Forward system shortcuts (global hook)** is on by default. Turn it off to keep system shortcuts such as `Alt+Tab` and `Win+D` on the local PC. The session window still forwards ordinary keys. This setting applies to all sessions and persists across restarts.

**Key mapping**

Click the keyboard icon on the session toolbar to open **Key mapping**. Choose **Add key remapping**, select the local key on the left and the remote key on the right, then choose **Save**. For example, map Right Alt to Win and hold Right Alt while pressing `R` to open Run on a Windows host.

You can choose the left and right variants of Ctrl, Alt, Shift, and Win (Control, Option, Shift, and Command on Mac), as well as Caps Lock, F1–F12, Esc, Tab, arrows, letters, numbers, and other keys. Each local key can have one rule. Several keys can share a target. A rule for a specific side takes precedence over the general modifier setting. Use the switch to pause a rule or the delete button to remove it.

When connecting between macOS and Windows or Linux, you can also choose a layout or change any of the three modifiers directly.

| Layout | Mac keys sent for Ctrl, Win and Alt on Windows, in order |
|---|---|
| Original keys | Control, Command, Option |
| Familiar shortcuts (desktop default) | Command, Control, Option |
| Physical positions | Control, Option, Command |

For example, choose **Familiar shortcuts** to copy on a Mac with Ctrl+C. Your operating system may intercept some shortcuts before CrossDesk can forward them.

Choose **Save** to apply the changes immediately. CrossDesk remembers them for each remote operating system. For matching layouts, the original keys are used by default and you can adjust the three modifiers directly. If an existing override is marked **This device only**, choose **Restore defaults** and save to use the platform settings again.

For Windows, macOS, and Linux X11 hosts, **Video settings → Resolution** also lists supported desktop resolutions for the selected monitor. Changes take effect without reconnecting; when the last controller disconnects, the display mode from before the first change is restored. Linux hosts require X11 capture and a RandR-capable display server. Resolution changes are unavailable on Wayland, XWayland, and displays with custom scaling or panning. Fixed choices come from the monitor or virtual display server.

Open **Video settings** from the desktop toolbar or the floating menu on Android, iOS, or HarmonyOS. Drag the **DPI** slider to the right to enlarge text and controls on the remote desktop. Release to apply the change. The slider appears when the selected display offers multiple scaling levels. On mobile, changing DPI keeps **Match this screen** enabled if you selected it.

Desktop and mobile controllers remember each confirmed DPI setting by remote device and monitor. They keep separate settings for a temporary virtual display and its physical monitor. When you reconnect or switch to that display, CrossDesk reapplies the saved level if it is still supported. Automatic changes pause in view-only mode, while the remote desktop is locked, or while another controller is connected. CrossDesk tries to restore the original scale when the last controller disconnects.

- **Windows** uses the selected monitor’s scaling levels and keeps the resolution unchanged.
- **macOS** uses display modes with the same aspect ratio. A higher DPI reduces the logical desktop size and changes the resolution shown in the menu. If you later select a fixed resolution, that display mode takes precedence.
- **Linux** supports single-monitor desktops. CrossDesk uses GNOME scaling levels when available on X11 and Wayland. Wayland requires a GNOME logical layout that matches the shared screen. The DPI slider can appear on its own when resolution controls are unavailable. Xfce on X11 uses its settings service to adjust font DPI. Other compatible X11 environments use Xft font DPI. You may need to reopen some apps to see the change.

<p align="center">
  <img src="images/desktop-stream-video-settings-en.png" width="800" alt="Current session video menu with resolution, quality, capture frame rate, and video preference; the background is a public page used for demonstration" />
</p>

**Resolution matching is off by default on desktop and mobile.** CrossDesk remembers your choice for each remote device and display. When you reconnect or switch displays, CrossDesk matches the resolution only if you enabled matching for that display.

When you control a Mac, CrossDesk remembers resolution matching, fixed resolution, and DPI by display UUID. A virtual display can keep these settings when macOS assigns it a new display number, provided its UUID stays the same and is unique among online displays. If multiple online displays share a UUID, CrossDesk uses their display numbers to distinguish them. Update both the remote Mac and the controller to use this feature.

On desktop, open **Video settings** to find **Match window** just below the **Resolution** selector. The selector shows the actual remote resolution and lists only supported fixed sizes.

On Android, iOS, and HarmonyOS, open **Video settings** from the floating menu to find **Match this screen** just below the **Remote display resolution** selector. With matching enabled, CrossDesk waits for the video area to settle after rotation or a split-screen resize before adjusting the remote resolution. When controlling a Mac in landscape, CrossDesk scales shorter virtual desktops to 720 points high where supported, preserving the aspect ratio and leaving room for app windows, the menu bar, and the Dock. Pinch zoom affects only the local view. Matching pauses in view-only mode, in picture-in-picture, in the background, and while another controller is connected.

On desktop and mobile, turning off the switch keeps the current resolution if it is listed. Otherwise, CrossDesk tries the last physical display resolution, then the closest available size. You can also select a fixed resolution directly. The switch turns off once the host confirms the change.

During automatic or manual resolution changes, **Adjusting screen size** appears at the top of the remote view. If video settings are open, it appears below the resolution selector. The notice disappears when the new picture arrives.

**The computer’s physical display may temporarily turn off.** If the available modes cannot match the video area, a supported host can move the desktop to a temporary virtual display. If creation fails, CrossDesk chooses an available mode, which may leave black bars. The menu shows the actual resolution.

In fullscreen on a Mac, **Match window** uses the space available below the camera housing. If the aspect ratios differ, including when you use a fixed resolution, a dimmed, blurred extension of the picture fills the margins on either side or above and below. The entire remote desktop stays visible, and pointer mapping stays the same.

**On a Linux X11 host**, CrossDesk matches the selected display to the logical size of the video area once the controller window settles. Windows, macOS, and Linux controllers support this feature. Matching requires one controller and no detached display windows. With privacy mode off, physical monitors use the nearest available mode, so black bars may remain. CrossDesk keeps the current resolution if resizing would overlap a neighboring display.

On a single-monitor Xorg desktop with an available [EVDI virtual display](LINUX_EVDI.md), CrossDesk can keep your applications in the current session and temporarily switch to a custom size. **The local panel turns off while the virtual output is active.** CrossDesk reuses the virtual display when resizing, including during privacy mode. To restore the physical monitor, turn off privacy mode and select a fixed resolution, or disconnect the last controller. Set `CROSSDESK_EVDI=0` before launching the host to disable this feature.

A [private Xvfb desktop created by CrossDesk](HEADLESS_EN.md#create-a-separate-virtual-desktop) can use temporary custom sizes. If the window exceeds the startup dimensions, CrossDesk scales the target down proportionally. Selecting a fixed mode or disconnecting the last controller removes the temporary mode. Linux controllers can use either X11 or Wayland.

When you control a Mac’s primary display from macOS, Windows, or Linux and both devices support window matching, CrossDesk matches the remote desktop to the video area in logical points. After you resize, maximize, switch to fullscreen, or move the window between monitors, CrossDesk waits for the video area to settle before updating the resolution. A 1440 × 900 point viewport can use a 2880 × 1800 capture surface on a Retina display. Video quality, codec limits, and bandwidth still affect the stream.

With **Match this screen** or **Match window**, the remote Mac records the layout of ordinary windows on the current desktop. After each resolution change, CrossDesk adjusts window positions and sizes in proportion to the available width and height, excluding the menu bar and Dock. It tries to restore the layout when the last controller disconnects. Adjusting other apps’ windows requires Accessibility permission. Fixed-size windows, including the CrossDesk main window, only change position. CrossDesk skips fullscreen and minimized windows and respects each app’s minimum size.

**The remote Mac’s physical displays may temporarily turn off.** CrossDesk first tries an existing mode. On macOS 14 or later, if the aspect ratio does not fit, it can move the desktop to a temporary virtual display. Local input remains available. Headless Macs can use an existing virtual mode or a temporary display for custom sizes. Window matching requires a single controller with no detached physical displays. On macOS 13 or if virtual display creation fails, CrossDesk matches the closest available mode. Black bars may remain.

When the Mac rebuilds a virtual display for screen or window matching, it tries to include the previous resolution and up to three earlier resolutions on the same display. Switching back to a supported mode avoids another rebuild. A new size or a mode that macOS cannot reuse may still cause a brief pause. The Mac clears this history when virtual display matching ends or you disconnect.

On a Mac host, select a fixed resolution or disconnect to exit window matching. When privacy shares the virtual display, CrossDesk resizes it while keeping the physical displays off. To restore the physical displays, turn off privacy before leaving window matching or disconnect the last controller.

When controlling a Windows primary display that supports window matching from Windows, macOS, or Linux, CrossDesk matches the pixel dimensions of the session’s video area. After you resize, maximize, or enter fullscreen, CrossDesk waits for the video area to settle. Desktop panels, the Dock, and the title bar are excluded.

When creating the virtual display, CrossDesk tries to include the regular, maximized, and fullscreen window sizes. On a Mac controller, this lets you return to the original window size even when the session opens in fullscreen. Dragging the window to a new size may briefly pause the video while CrossDesk recreates a virtual display.

During privacy mode on Windows, CrossDesk first tries to resize the active virtual display. For a new size, it keeps one virtual display active while it prepares the other. If the driver or service cannot provide a second display, you can still switch between existing resolutions. If the new size is unavailable, the desktop stays on a working virtual display and black bars may appear.

If the connection does not support window matching, CrossDesk uses the resolution and scaling of your primary display to fit about as much content on the remote desktop. CrossDesk updates the match when you switch the primary display or change its resolution or scaling. Moving the session window to another screen leaves the remote resolution unchanged.

CrossDesk uses the scaled desktop size on macOS. If the Mac controller’s primary display has a camera notch, CrossDesk matches the fullscreen safe area, which can be shorter than the panel’s pixel height. On Windows, CrossDesk accounts for each monitor’s display scaling. For example, a local desktop of 1536 × 960 matches a remote Windows resolution of 1920 × 1200 at 125% scaling if that mode is available. Automatic resolution matching leaves system scaling unchanged and assumes 100% scaling when an older Windows host provides no scale information.

**The Windows host’s physical displays may go dark temporarily.** If the primary display cannot match the pixel dimensions of the video area, CrossDesk tries to create a virtual display at that resolution. The host’s windows move to the virtual display. With privacy off, local input stays available and selecting a fixed resolution returns to the physical display.

Both peers must support this feature. CrossDesk switches automatically only when one controller is using the host’s primary display with no other physical displays open in separate windows. A second controller joining restores the physical displays unless privacy is using the matched virtual display. After switching to the virtual display or restoring the physical displays, CrossDesk tries to bring fully offscreen application windows back into the visible work area. With privacy off, if the driver cannot provide the requested size or capture fails, CrossDesk returns to the physical display and chooses an available mode based on the difference in dimensions and the area of black bars. Some black bars may remain. The menu shows the active remote resolution.

Desktop and native mobile controllers remember each fixed resolution you select and successfully apply per remote device and display. On reconnection, CrossDesk requests that mode again if the display still supports it. To clear the fixed resolution for that display, turn on **Match window** on desktop or **Match this screen** on mobile.

#### Desktop streaming bitrates

Each cell shows the **recommended budget / maximum video target** in Mbps, rounded. The recommended budget represents sustained motion on an SDR desktop. Static content, limited bandwidth or a slow decoder can use less. The 15 FPS column applies to DeskHub previews. Updated hosts support all three preferences at this cadence.

| Resolution | 15 FPS | 30 FPS | 60 FPS | 120 FPS | 144 FPS |
|---|---:|---:|---:|---:|---:|
| 320 × 180 | 0.09 / 0.12 | 0.17 / 0.25 | 0.35 / 0.5 | 0.49 / 0.71 | 0.54 / 0.77 |
| 480 × 270 | 0.2 / 0.28 | 0.4 / 0.56 | 0.8 / 1.1 | 1.1 / 1.6 | 1.2 / 1.7 |
| 640 × 360 | 0.4 / 0.5 | 0.8 / 1 | 1.6 / 2 | 2.3 / 2.8 | 2.5 / 3.1 |
| 960 × 540 | 0.9 / 1.2 | 1.8 / 2.5 | 3.6 / 5 | 5.1 / 7.1 | 5.6 / 7.7 |
| 1280 × 720 | 2 / 2.5 | 4 / 5 | 8 / 10 | 11.3 / 14.1 | 12.4 / 15.5 |
| 1920 × 1080 | 4.2 / 5 | 8.5 / 10 | 17 / 20 | 24 / 28.3 | 26.3 / 31 |
| 2560 × 1440 | 8.5 / 10 | 17 / 20 | 34 / 40 | 48.1 / 56.6 | 52.7 / 62 |
| 3840 × 2160 | 12.5 / 16 | 25 / 32 | 50 / 64 | 70.7 / 90.5 | 77.5 / 99.1 |

**Quality priority** preserves the resolution allowed by the viewport and quality setting and adjusts the frame rate down to a target of 5 FPS as the stream’s media budget falls. On native connections, small updates such as a ticking clock can cost much less than full-screen motion. When the network is stable, the sender uses recent encoded frame sizes to try a higher frame rate within the same budget, up to 30 FPS or the configured rate if lower.

**Frame-rate priority** keeps the requested cadence and can try a resolution at 60% of its recommended motion budget. **Balanced** restores resolution at 30 FPS, or the configured rate if lower, then spends additional bandwidth on frame rate. Its ordinary spatial threshold is 48% of the recommendation at that cadence. Native high-quality HEVC uses its own text budget. Actual upgrades also depend on encoder queues, keyframe size and transport feedback. Browser sessions also apply negotiated decoder limits and a network frame-rate cap. The table gives the ceiling for each resolution and frame rate. DeskHub shares bandwidth across sessions, and audio, RTP and repair traffic consume part of the total.

For comparison, LiveKit screen-share presets use 1.5 Mbps for 720p15, 2 Mbps for 720p30, and 5 Mbps for 1080p30. CrossDesk calculates a sustained-motion budget and a separate threshold for trying a higher resolution at each cadence. [LiveKit screen-share presets](https://github.com/livekit/client-sdk-js/blob/main/src/room/track/options.ts#L514-L524)

The 60 FPS recommendations for 720p through 4K use YouTube's H.264 ingest guidance. The high-motion ceilings draw on Moonlight's interactive defaults, with 4K60 set to 64 Mbps so one 144 FPS stream has a payload ceiling of about 99 Mbps. Repair traffic or additional sessions can reduce the payload available under DeskHub’s shared budget. Intermediate sizes are interpolated by pixel count. Rates scale linearly through 60 FPS and by the square root of the frame-rate ratio above 60 FPS. The lower-resolution tiers and 4K ceiling are CrossDesk policy choices. [YouTube encoder guidance](https://support.google.com/youtube/answer/2853702?hl=en) · [Moonlight bitrate defaults](https://github.com/moonlight-stream/moonlight-qt/blob/master/app/settings/streamingpreferences.cpp#L347-L397)

<a id="settings"></a>

## Client settings and updates

On desktop, open **Settings → General → Theme** to choose **Follow system** (default), **Light**, or **Dark**. Saving applies the theme to open CrossDesk windows and keeps the preference for the next launch.

Open **☰ → Settings** in the top-right corner, choose **General / Shortcuts / DeskHub**, and click **Save** to apply changes. Switching tabs preserves pending changes; **Cancel** discards them. General settings are grouped into interface, video, networking, and further sections available by scrolling. Configure codecs and connections before connecting; some settings are disabled during an active session. Adjust ordinary session quality, frame rate, and video preference from its toolbar.

<p align="center">
  <img src="images/desktop-settings-en.png" width="720" alt="Updated General settings with General and DeskHub tabs, language, video codec, and networking options" />
</p>

| Setting | Purpose |
| --- | --- |
| Language | Follow the system by default, or select Simplified / Traditional Chinese, English, Russian, Japanese, Korean, German, French, Spanish, Brazilian Portuguese, Turkish, Hebrew, Vietnamese, or Arabic. See [localization](../localization/README.md) (Chinese) |
| Video Encode Format | Choose H.264, H.265, or AV1. The default, H.265, falls back to H.264 when either peer lacks support. Select H.264 to use it exclusively. Upgrading maps the combined H.264/H.265 setting to H.265 and preserves AV1. Windows and CUDA-enabled Linux x86-64 builds support hardware AV1 encoding and decoding on compatible GPUs. Macs encode AV1 with SVT-AV1 and can decode it in hardware on supported models. Desktop software fallbacks are SVT-AV1 for encoding and dav1d for decoding. |
| Low-load encoding | On by default. New desktop connections prefer the encoder’s low-load settings when available. |
| Pause video when minimized | On by default. Minimizing a regular control window reduces local video decoding work. Remote audio stays on when the window loses focus or is minimized. Use the speaker button in the session toolbar to mute it. |
| Connection mode | ID connections only, IP direct only, or ID and direct IP. New installations default to ID and direct IP. |
| Use third-party network time | Off by default. If work requires a different system date, turn this on and save. CrossDesk uses Roughtime to check ID server certificates and relay credential expiry without changing your system clock. In dual mode, direct IP connections also use this time to create and verify certificates. At startup, connections wait for verified time and the client retries automatically. IP-only mode and proxy configurations continue to use system time. Allow outbound IPv4 traffic on UDP port 5319. |
| Force Relay | When off, automatically select a connection path with P2P and TURN relay fallback; when on, use relay connections only |
| Save remote screen previews | On by default. When disabled, the thumbnail area shows the remote device’s platform and existing previews are cleared; connection records and passwords are preserved |
| Sound on controller only | Off by default. Enable and save on the host. Muting starts with the first listener and ends when the last listener stops or disconnects. Windows mutes active playback devices, including devices connected while listening, and leaves standard VB-CABLE available. CrossDesk keeps outputs muted when the default changes and mutes them again if you unmute them in Windows. To play sound on the host as well, turn this option off and save. Linux mutes the default output. Apps routed to other Linux outputs can still play locally. macOS requires version 14.2 or later and permission to record system audio. |
| Capture all audio outputs | Available on supported Windows hosts. Off by default, so only the default playback device is shared. Enable to include other outputs, including virtual audio devices. This setting does not change which devices are muted locally. |
| Privacy screen on connect | Off by default. Enable it to turn on the privacy screen when a controller connects. The controller can also toggle it from the session toolbar. |
| Privacy screen mode | Windows x64 and macOS default to **Privacy notice** and also offer **Black screen**. On macOS 13, **Turn off physical displays** is disabled. If a saved configuration requests it, CrossDesk uses **Black screen** and leaves the physical displays on. In the x86 build, only **Turn off physical displays** is selectable. This mode requires VDD on x64 or ARM64 Windows. The other two modes appear dimmed. Select **Turn off physical displays** and save to use it the next time privacy starts. Windows uses the CrossDesk virtual display driver and macOS 14 or later uses a virtual display. Ending privacy or disconnecting without locking restores the original display layout. On Windows, **Turn off physical displays** also works when a signed-in user locks the computer. With automatic privacy enabled, reconnecting to the lock screen isolates physical displays before waking the virtual display. When the last controller locks and disconnects on a Modern Standby system, CrossDesk keeps physical displays isolated until local input, session unlock, or a controller reconnects. On traditional sleep systems, CrossDesk waits for Windows to confirm the lock and display sleep before restoring the original layout. If locking fails, the wait times out, or the sleep request is canceled, the layout is restored and the displays may light up. Linux X11 defaults to **Black screen**. On a single-monitor Xorg desktop with an [EVDI virtual display](LINUX_EVDI.md), you can also select **Turn off physical displays**. Window matching is optional. If it shares the virtual display, select a fixed resolution after ending privacy or disconnect the last controller to restore the physical monitor. Wayland sessions currently do not support privacy screens. |
| Allow privacy screen unlock while controlled | Lets someone at the computer exit the privacy screen with the local keyboard shortcut. Applies to every privacy screen mode. |
| Lock screen on disconnect | Off by default. When enabled, CrossDesk requests a desktop lock after the last controller disconnects, on desktops that support locking. When disabled, desktop, Android, iOS, and HarmonyOS controllers can choose **Lock and disconnect**. In view-only mode, when the host lacks lock support, or while other controllers are connected, closing the desktop session window disconnects without requesting a lock and keeps the saved choice. |
| Network proxy | In Network settings, select **Use fixed system proxy** or **Manual setup**. For manual setup, enter an HTTP or SOCKS5 endpoint and any required credentials separately. **Test proxy** checks the current settings against the ID signaling service. **Save** applies them to incoming and outgoing ID sessions on this computer. Saving **No proxy** clears saved manual proxy settings. |
| Signaling server | Choose Manage to add servers. Select one and save. |
| Keep computer awake | Under **General → Startup & background**, choose **Disabled** (default), **Only when plugged in**, or **Always**. While enabled, CrossDesk requests that the system stay awake when idle even without a remote connection. The display can still turn off. Quitting CrossDesk releases the request. This setting cannot wake a computer that is already asleep. |
| Auto Start | Linux DEB installations can keep the [X11 sign-in screen](#linux-x11-login) connection open when the bound user signs in to an X11 desktop. Installed Windows Release builds use the same ID and password before and after sign-in, with the GUI attaching to the background service after login. Unavailable in portable and Debug Windows builds. With Auto Start enabled, CrossDesk starts in the system tray at desktop login. Open the main window from the tray. |
| Enable Daemon | On Windows / macOS / Linux desktops, saving immediately enables or disables restart after an abnormal exit. Normal exit or logoff does not relaunch the app; headless console mode does not use the built-in daemon |
| File Save Path | Choose where received files are saved |

With a network proxy enabled, the computer connects to both signaling and the TURN/TCP or TURN/TLS relay through that proxy. The proxy must permit both destinations. A successful check confirms ID signaling connectivity. Relay connectivity is verified when a session starts. HTTP 403 means the proxy refused the displayed target. HTTP 407 means it requires authentication. The default public signaling port is TCP 9099. Self-hosted connections use the configured port.

An existing HTTP proxy keeps its signaling-only behavior after upgrading. To route video, audio, input and files through the proxy, select manual mode and save. System mode reads a fixed proxy endpoint. Networks that require PAC/WPAD or per-destination exceptions need a manual endpoint suitable for both services. A Windows host running before sign-in needs access to the saved endpoint. HTTP Basic and SOCKS5 username/password credentials travel over the client-to-proxy TCP connection. Use these modes over a trusted network.

<details>
<summary>Windows v1.7.10 shows “ID service reachable” during the proxy test but “Disconnected from server” after saving</summary>

**Test proxy** opens a short-lived connection to check that the signaling service is reachable. After you save the settings, the client still needs to sign in with its device ID. With a self-hosted server and **Use fixed system proxy** or **Manual setup**, v1.7.10 may fail to parse the signaling server address before sign-in.

1. Click **Reconnect**. If the client stays offline, [export diagnostic logs](#feedback). Check `host/minirtc.log` from the time you saved the settings through the reconnect attempt. Without a separate background host, check `minirtc.log` at the root of the ZIP.
2. If you see only `Websocket transport is unavailable` when reconnecting, look back for `Invalid signaling server address` just after saving. If you find that address error, verify the hostname and port of your self-hosted server. If both are correct, you may have encountered a known issue in v1.7.10. Open **Menu → About → Check for updates** and look for a release that includes the fix.
3. **Saving “No proxy” clears the manual proxy address, username and saved proxy password.** Only try a direct connection if your network allows it and you can re-enter these settings. Save the change, reconnect to compare the result, then restore your original settings.

</details>

On Android, iOS / iPadOS, and HarmonyOS phones and tablets, open **Settings → Server → Network proxy**. Existing HTTP addresses initially apply only to signaling. To route a remote session, enable **Use proxy for remote sessions**, enter an HTTP or SOCKS5 proxy that permits unauthenticated access, and tap **Done**. Clear the address to restore direct access.

The connection mode in the Network group is independent of the relay settings used for ID connections:

<p align="center">
  <img src="images/desktop-settings-network-en.png" width="720" alt="Network connection settings" />
</p>

<details>
<summary>Advanced: adjust initial connection bandwidth</summary>

Most users can keep the defaults. Try the session’s video quality and frame rate controls first.

Quit the client, edit the `[Settings]` section in its cache directory's `config.ini`, then restart:

```ini
[Settings]
direct_start_bitrate_bps = 2500000
relay_start_bitrate_bps = 1500000
disable_receiver_padding_probing = true
```

Both values are in bps and set the local native media sender's initial congestion-control estimate for P2P / direct IP and TURN relay paths, respectively. The defaults are 2.5 Mbps for direct connections and 1.5 Mbps for relayed connections. Both accept 300000–20000000 bps. Upgrades preserve valid values already in the file. Missing or invalid values use the corresponding default, which is written to the file on startup. If an entered value is invalid, a dismissible notice at the bottom of the main window lists the affected setting and its default. You can still connect to a device while the notice is visible. Network feedback continues to adjust bandwidth, and DeskHub bandwidth budgets still apply. To change the stream you watch remotely, edit the host that sends the video. Browser connections use separate bandwidth control and are unaffected.

The file is in `~/.cache/CrossDesk/` on macOS / Linux (`CrossDesk/` under `XDG_CACHE_HOME` when set), and `%LOCALAPPDATA%\CrossDesk\cache\` for installed Windows Release builds. Windows Debug builds use `cache/` under the working directory; portable builds use `data/` beside the executable.

With a Windows background host configured, the INI string in `host_config` inside `%ProgramData%\CrossDeskUnattended\shared-identity.json` is authoritative. An administrator must stop both the GUI and background service before editing these entries there, then restart both. Editing only the user cache or `host/config.ini` is overwritten by the shared configuration on startup.

The desktop default for `disable_receiver_padding_probing` is `true`, suppressing padding probes on connections that have not yet sent local video. Set it to `false` to restore receiver-side padding probes. After local video starts, normal probing and bandwidth recovery during static content remain available. Missing or invalid values use the default; existing explicit settings are preserved. It applies to native direct and relay connections, uses the configuration locations and restart procedure above, and is included in the Windows background host's shared configuration.

</details>

### DeskHub video transmission

Use **Settings → DeskHub** to configure wall sessions together. Saving applies changes immediately to current DeskHub sessions and future connections; ordinary connections are unaffected.

| Setting | Purpose |
| --- | --- |
| Resolution limit | Auto, 320 × 180, 640 × 360, 1280 × 720, 1920 × 1080, 2560 × 1440, 3840 × 2160, or Original resolution; Auto adapts to grid / enlarged views, while fixed limits preserve aspect ratio without upscaling the source |
| Frame rate | Follow device settings, or choose 15 / 30 / 60 / 120 / 144 FPS |
| Video budget | Defaults to 20 Mbps; choose 2 / 5 / 10 / 20 / 50 / 100 Mbps, shared by compatible DeskHub sessions with priority for enlarged views. Audio, file transfers, and ordinary connections are excluded; this is not a hard limit on instantaneous traffic |

<p align="center">
  <img src="images/desktop-settings-deskhub-en.png" width="720" alt="DeskHub video settings with Auto resolution, Follow device settings frame rate, and a 20 Mbps video budget" />
</p>

Devices supporting preview subscriptions can pause video while their views are hidden and resume when visible. Older hosts fall back according to their capabilities, so not every resolution, frame-rate, or bandwidth setting will apply.

### Check for updates

CrossDesk checks for new versions on startup. You can also open **Menu → About → Check for updates** and read the release notes. Save your work and finish file transfers before starting a manual installation.

Supported desktop installations download updates automatically by default. To opt out, turn off **Automatically download updates** under **Menu → Settings → General → Startup & background** and select **Save**. Click the progress bar in the bottom-right corner of the main window to view update details. Once CrossDesk verifies the package, select **Install new version** in the same spot to open the confirmation dialog. On macOS and Linux, confirm the installation manually and approve the system prompt.

Only Windows offers **Install updates when idle**, which is off by default. If you enable it, CrossDesk waits for five minutes of inactivity before attempting to install an update. System approval is still required. See the [update guide](UPDATER.md) (Chinese) for recovery steps.

<a id="feedback"></a>

### Feedback and diagnostic logs

Open **☰ → Feedback & suggestions → Export diagnostic logs** in the main window and open the ZIP at the path shown. For Windows capture issues, start with `crossdesk-wgc.log`. Service and session helper logs are under `service/` and `session_helper/`. Logs from a background host with a separate log directory are under `host/`. If the host disconnects during the current GUI session, the exporter checks its last reported directories and notes this in the manifest. If a portable session helper uses its account profile, look under `profile/session_helper/`.

The archive includes current logs and up to three rotated files per log. The newest backup ends in `.1.log`. Log contents are limited to 24 MiB in total. Larger collections retain the end of each file, with more space for current logs and newer backups. `environment.txt` lists the version, source revisions, each exported log’s time range, and any truncation or read failures.

The archive contains unredacted logs. Review them before selecting **Give feedback on GitHub**. Include the time of the issue, both operating systems and versions, and the connection mode in your report.

<p align="center">
  <img src="images/desktop-feedback-en.png" width="720" alt="Feedback and suggestions with GitHub feedback and diagnostic log export buttons" />
</p>

<a id="trusted-devices"></a>

## Trusted devices and pairing

If the computer enables **Only allow trusted devices**, first copy the controller’s pairing information, add it to the computer’s trusted list, and compare fingerprints. On desktop, open **Settings → General → Privacy → Manage trusted devices**; on iOS, Android, and HarmonyOS mobile, open **Settings → This device’s pairing info**. The connection password is still required.

Check that every controller you intend to use supports pairing before enabling the restriction. The current CLI and MCP, which uses the CLI to connect, cannot access a host with this restriction enabled. See the [pairing and migration guide](CONNECTIONS.md#trusted-devices) (Chinese).

<a id="mobile-input"></a>

## Touch controls on phones and tablets

The native iOS, Android and HarmonyOS controllers offer these input modes in the floating session menu.

Drag the floating button and release it to dock it on the nearer side. CrossDesk remembers the side, the relative height and your mute setting for the next connection.

In **View only**, you can follow the pointer on the selected display when the remote computer reports its position. The pointer stays aligned with the desktop as you zoom or pan. Turn off **View only** to click on the remote computer.

| To do this | Choose this mode |
| --- | --- |
| [Wake on LAN](#wake-on-lan) | This option is hidden in the current version’s device menu on phones and tablets. |
| Update a saved password | Open **…** on the device card in **Recent connections** and select **Edit connection password** or **Edit lock-screen password**. Enter the new password and tap **Save**. This leaves the remote computer’s passwords unchanged. Mobile controllers support automatic unlock for Windows only. For a domain name, first connect successfully with **Save password** selected to verify the device. |
| Watch without sending input | Tap a recent device card to connect. To watch, choose **View only** from the card’s **More actions (…)** menu, or turn on **View only** in the Remote desktop panel before connecting. During a session, use **View only** in the floating menu to switch modes. Turning it on releases held keys and buttons and pauses remote keyboard, pointer, touch and game input. Pinch to zoom the local view and drag with two fingers to pan while zoomed in. |
| Move the pointer or click a specific spot | **Relative mouse** moves the pointer like a trackpad. **Absolute mouse** clicks where you tap, including when the mouse bar is visible. |
| Click the edges of the remote desktop with an external mouse on Android | CrossDesk uses the system pointer speed by default. In full screen, move the mouse over the remote desktop and press **Ctrl+Alt+Enter** to capture it for easier access to the close button and taskbar. Press the shortcut again or use the Back gesture to release it. For automatic capture, turn on **Auto-capture mouse in full screen** under **Settings → Mouse control**. |
| Click a small target precisely | Show the **Virtual mouse**. In relative mode, slide a finger across the video to aim the arrow, then press the virtual left button. |
| Middle-click, drag, or scroll | Tap the virtual mouse wheel to middle-click. To drag with the middle button, hold the wheel still for about 350 ms, then slide your finger. Lift to release. Swipe up or down without pausing to scroll. |
| Move the desktop under a fixed pointer | Turn on **Pin pointer** in the floating menu or **Pin the virtual mouse pointer** in **Session settings → Mouse control**. Tap **Virtual mouse** to show the panel. Hiding or showing it preserves the current pan and zoom. The desktop opens centered. Rotating into landscape at 1× or pinching back to 1× in landscape centers it again. The buttons sit toward the lower right with space beneath them, and the arrow sits just above the panel near its left edge. Drag the desktop with one finger to bring a target under the arrow, then use the buttons or wheel. All four corners are reachable at the original size and when zoomed in. |
| Keep the mouse buttons near the pointer | Tap **Follow pointer** next to **Pin pointer** in the floating menu, or turn on **Virtual mouse buttons follow the pointer** under **Session settings → Mouse control**. Drag the top edge of the virtual mouse panel. The pointer stays just above the panel near its left edge. When the panel reaches the screen edge or keyboard, keep dragging to pan the desktop and reach all four corners at any zoom level. Turning on either pointer mode turns the other off. |
| Reposition the mouse buttons | Turn off both **Pin pointer** and **Follow pointer**, then drag the top edge of the panel. The panel starts in the lower-right corner and returns to its previous position when you turn off **Follow pointer**. |
| Reverse vertical scrolling | Turn on **Reverse scroll direction** in the floating menu or under **Session settings → Mouse control**. This reverses vertical scrolling with a mouse, trackpad, virtual wheel or two fingers in mouse mode. Horizontal scrolling and native touch gestures stay the same. |
| Pinch to zoom inside a remote app | Turn on **Native touch**. The remote app receives the touch contacts and handles the gesture. Outside game mode, turn it off to return to mouse gestures. |
| Use the virtual mouse in a game | Tap **Virtual mouse** in the floating menu. Drag the top strip to move the pointer and panel together. Swipe open space to turn as usual. Tap **Hide mouse** to hide the panel. Game mode starts with the panel hidden and remembers its visibility separately. |
| Select a point on a map in game mode | On a host that supports touch input, open **Game mode** and tap a waypoint outside the controls. You can tap while holding the stick and swipe open space to turn. Also turn on **Native touch** to drag or pinch the map. |
| Choose a game layout | **Game mode** starts with **Blank layout** and no on-screen controls. In the floating menu, tap **Edit game controls**, then tap the layout name to switch to **WASD** for a stick and four action buttons. Game mode remembers the last layout you used. |
| Add or remove game controls | In **Edit game controls**, tap **+** to add a directional stick, keyboard key or mouse button. Each layout supports one stick and any number of action buttons. Tap the stick or a button to select it. Drag to move it, pinch to resize it or tap again to rebind or delete it. Tap the up and down arrows to move the toolbar and the checkmark to resume play. |
| Turn continuously with an external mouse on Android | If the host supports relative mouse input, open **Game mode** and move the mouse over the remote picture. Press **Ctrl+Alt+Enter** to toggle capture. You can also use the Back gesture to release the mouse and click the picture to capture it again. |

In either mouse mode, tap to left-click, tap twice to double-click, and slide one finger to move the pointer. To drag a file, hold one finger on it, move it, then lift to drop. Tap with two fingers or use the virtual right button to right-click. A two-finger tap targets the current pointer in relative mode and the midpoint between your fingers in absolute mode. Slide two fingers together to scroll horizontally or vertically, or pinch to zoom the local view. Drag three fingers to pan a zoomed view or reveal an area covered by the keyboard at 1×.

On Android, iOS, iPadOS, and HarmonyOS phones and tablets, open **File transfers** in the floating menu.

- Choose **Send file** to select one or more local files and send them to the computer in order.
- Choose **Remote files** to browse the computer’s home folder or drives. Open a folder, select up to 256 files, and tap **Download**. Save each completed file from the transfer list. On Android, save before disconnecting. On iOS and iPadOS, you can also share files from `Documents/Received`.
- View-only mode prevents browsing and starting transfers. If remote browsing is unavailable, open **Controlled** in the computer’s CrossDesk window, select your phone or tablet, and choose **Send file**.

**Show the keyboard when you tap a text field**

Under **Session settings → Keyboard**, turn on **Show keyboard when tapping a text field** for all sessions or for one computer. This option is off by default.

Tap an editable field on the remote computer to open the system keyboard on your phone or tablet. Use the button above the keyboard to switch to the virtual keyboard. Your current keyboard stays open when you tap another field or a blank area. If you dismiss it, it stays closed until you tap a field again.

Windows, macOS and Linux hosts first check the app’s accessibility information. If a custom editor cannot be identified, the host checks the existing video frames for a blinking vertical caret near your tap. This can take up to two seconds. The host sends only the detection result.

The keyboard stays closed for recognized password fields and read-only areas, in view-only sessions or game mode, and when an external keyboard is attached. If the caret is steady or far from your tap, or the host is running an older version, open the keyboard from the floating menu.

**Customize an external keyboard**

On Android, iOS, iPadOS, and HarmonyOS, open **Key mapping** in the floating menu. Choose a layout or change individual modifiers, then tap **Save**. Mobile devices use the original keys by default. Changes apply only to external keyboards. The on-screen keyboard, shortcut bar and touch game controls keep their own settings.

If your tablet intercepts the Win key, choose **Add key remapping** under **Key mapping**. Map Right Alt, Right Option, or Caps Lock to Win and tap **Save**. Hold the selected key and press `R` to open Run on the remote Windows computer. Choose a key your operating system passes to the app. Caps Lock may still toggle on the tablet.

**Copy text between a phone or tablet and a computer**

On the computer, enable **Settings → General → Privacy → Clipboard sync**. Each transfer supports up to 128 KiB of UTF-8 text.

On iOS, iPadOS, Android and HarmonyOS phones and tablets, **Auto-sync clipboard text both ways** is on by default. Sync starts with the first copy after you connect. Turn it off in **Settings → Clipboard** before connecting or in **Clipboard** in the floating menu during a session. CrossDesk remembers your choice.

- To paste **on Windows**, copy text in another app on your phone or tablet. Return to CrossDesk, focus the destination in Windows and press `Ctrl+V` or right-click and choose **Paste**. Allow pasting on iOS or iPadOS, or clipboard read access on HarmonyOS, if prompted.
- To paste **on your phone or tablet**, copy text in Windows while CrossDesk is in the foreground. Switch to a local app, touch and hold the text field and choose **Paste**.

Sync replaces the clipboard on the other device. Turn it off before copying sensitive information such as passwords. CrossDesk pauses automatic access to the local clipboard in the background and in picture-in-picture. It checks for new local text when you return. **View only** stops sync. When you resume control, your saved setting applies starting with the next copy.

On HarmonyOS phones and tablets without clipboard read access, send local text manually. Incoming text can still replace your clipboard while sync is on.

For **manual transfer**, open **Clipboard** in the floating menu, type text or tap **Paste from this device**, then tap **Send text**. Focus the destination and tap **Paste to remote**. Tap **Copy to this device** to put received text on your local clipboard.

On iOS, Android and HarmonyOS phones and tablets, open **Settings → Session settings**, select a recent device, and turn on **Use device-specific settings** to start it with a copy of your global defaults. Changes to mute, floating button position, clipboard sync, input and video settings then apply to that device. Turning off device-specific settings clears that device’s custom settings and restores the global defaults. In-session changes to video quality, frame rate and adaptation preference are saved after the host confirms them.

**Settings → Enter Picture in Picture when switching apps** is on by default for all remote devices. Turn it off to hide the remote screen when you leave CrossDesk.

**Native touch** appears when the host reports support. Windows requires a regular user desktop with touch injection support. On Linux X11, CrossDesk needs write access to `/dev/uinput` and Xorg must recognize the virtual touchscreen. On Wayland, the desktop portal must grant touchscreen access to the shared session. HarmonyOS PCs require input injection permission. For a Mac host, use relative or absolute mouse mode.

<a id="ios"></a>

## Native iOS / iPadOS client

Install the native controller on your iPhone or iPad to access a remote computer. It cannot share the iPhone or iPad as a remotely controlled desktop.

1. Install from the [App Store](https://apps.apple.com/app/id6828859211), checking the listing for OS requirements. Alternatively, follow the [iOS guide](../apps/ios/README.md) to build and sign with Xcode; current source targets iOS 16+.
2. Enter a remote ID on the home screen, connect, and enter its password. Successful connections become available in the recent devices list.
3. When the video appears, aim and click with the virtual mouse, or use absolute mouse mode to tap a target directly. See [touch controls](#mobile-input).
4. Tap the floating icon to expand the menu, then switch displays, open the keyboard, toggle audio, or open **File transfers**. Received files are stored in `Documents/Received` and can be exported using the share button beside the transfer status.

When the iPad session window fills the screen, video and touch input extend to the edges. Floating controls stay inside the safe area. Black bars remain if the remote desktop and screen have different aspect ratios. In a smaller window, the video leaves room for system bars and window controls.

On iPad, the remote screen ignores finger touches while you write with Apple Pencil and for about 0.3 seconds after you lift the tip. A palm that stays on the screen won't trigger a click. On Windows hosts with native pen support, double-tapping the side of the pencil sends `Ctrl+Z` to undo by default. Under **Settings → Apple Pencil → Double-tap**, you can choose redo, switch between brush and eraser (`E`), or select **No action**. To assign another key combination, create a Windows shortcut in **Manage shortcuts**, then select it under **Double-tap**.

On iPad, choose **Key mapping → Familiar shortcuts** when using an external keyboard to control Windows or Linux. Command+C then sends Ctrl+C, and Control sends Win or Super.

In iOS mouse mode, pinch to zoom and drag with three fingers to pan while zoomed in. Two-finger swipes scroll the remote app. After the first video frame, switching apps can open Picture in Picture when the device and system settings allow it. Tap the PiP window to return to the session. The app follows the system or per-app language; see the [language guide](../localization/README.md).

<a id="android"></a>

## Native Android controller

The Android client supports Android 8.0+ arm64 phones and tablets. Install the signed APK from the [website](https://www.crossdesk.cn/) or [GitHub Releases](https://github.com/kunkundi/crossdesk/releases). See the [Android build guide](../apps/android/README.md) (Chinese) to build it yourself.

To update, go to **Settings → About CrossDesk → Check for updates**. If a new version is available, tap **Download and install update** and confirm in the Android installer. On first use, you may need to allow CrossDesk to install unknown apps in Android settings, then return and try again.

1. Run CrossDesk on the computer. Enter its device ID on the phone, connect, and enter its password.
2. Choose relative mouse (trackpad) or absolute positioning in Settings. Tap with two fingers to right-click, two fingers to scroll, and pinch to zoom. External keyboards and mice are supported.
3. Open the floating menu to switch displays, adjust video quality and frame rate, use the virtual mouse, send and receive files, inspect network statistics, and send clipboard text. Use the save action to export received files.
4. When switching apps, an active session uses system Picture in Picture when available, with a foreground service and notification as a fallback. Closing the Picture in Picture window or failing to start background session support ends the session.

Android can receive H.264 and AV1 video. Devices with hardware HEVC decoding can also negotiate H.265. The Android app acts as a controller only. Use **Privacy screen** in the floating menu to toggle the computer’s local cover and block its local keyboard and mouse when supported. The button shows the state confirmed by the computer.

<a id="harmonyos"></a>

## HarmonyOS support

HarmonyOS PC, phone, and tablet clients are development builds that need building and signing before installation. Select the package for your device type.

| Client | System and architecture | Features |
| --- | --- | --- |
| HarmonyOS PC (`2in1`) | API 26, arm64 | Controller and host roles, with the desktop UI, session management, DeskHub, and file transfer |
| HarmonyOS phones / tablets | API 20+, arm64 | Native mobile controller with remote video/audio, touch and external keyboard/mouse input, display switching, text clipboard, and bidirectional file transfer |

Mobile clients use the system file picker to send and export files; PC users can choose the receiving directory in Settings.

On HarmonyOS PC, CrossDesk needs clipboard read access to send copied text automatically. If you can only copy from the remote computer, check CrossDesk's clipboard permission in system settings. With clipboard sync enabled, you can also try pressing `Ctrl+V` in the remote window for a one-time paste. If the permission is missing, check that the [PC build and signing profile](../apps/harmony/README.md#pc-剪贴板权限) include it.

These are development builds. Follow the [HarmonyOS build guide](../apps/harmony/README.md) to build and sign them with DevEco before installation. PC screen capture and input control require system authorization, and physical-device and long-session validation are ongoing. See the [PC guide](../apps/harmony/desktop-port/README.md) and [mobile feature guide](../apps/harmony/MOBILE_PARITY.md) for permissions, platform differences, and validation coverage (Chinese).

<a id="linux-x11-login"></a>

## Control the Linux X11 sign-in screen after boot

Both Linux DEB packages support this feature. On the host, enable **Settings → Auto Start**, save, and approve the system prompt. You do not need terminal commands or a separate device password. Turning off Auto Start for the bound account also disables remote access before sign-in.

1. Check that CrossDesk has a device ID. Note the ID and connection password.
2. After reboot or logout, connect with those credentials and sign in to Linux on the remote screen.
3. Sign in to the bound account's X11 desktop. The picture pauses briefly. Video, keyboard and mouse control resume on the same connection when CrossDesk starts on the desktop. Input during the transition is discarded.

Upgrades automatically bind the one local user who has Auto Start enabled for the installed app. Accounts with Auto Start off remain unchanged. If several users have it enabled, turn it off and save, then turn it back on and authorize the desired account. Another user cannot replace a binding. To switch accounts, disable Auto Start in the original account first.

**Requirements and limits**

- The local `seat0` must have an X11 greeter with XTEST, valid X11 authorization for its own account and systemd-logind. The installer recognizes LightDM, GDM and SDDM. Choosing an X11 user desktop does not change the greeter's display protocol.
- The host uses the current server, device ID, connection password and trusted-device restrictions. Sign-in supports ID connections, video, keyboard and mouse. Files, clipboard, audio, privacy screen and IP-only mode are unavailable. An unconfirmed password change, an authenticated proxy or a profile unavailable at boot (for example an encrypted home directory) prevents access.
- The service waits up to 30 seconds after the greeter closes. Signing in to a different account or Wayland, a timeout, signing out or another session switch ends the connection. Wait for CrossDesk to come online before connecting again.
- Connections carried over from sign-in support video, keyboard and mouse control. The desktop user can disconnect one or all controllers from the controller list. While the service owns the ID, this computer can receive ID connections but cannot start outgoing ID connections. IP direct connections remain available if enabled. When all ID connections to the service end, the desktop app comes online with the same ID and full desktop features.
- The sign-in screen has no lock option. After sign-in, **Lock screen on disconnect** requests a desktop lock when the last controller leaves. If the setting is off, a sole controller can select **Lock remote device** before disconnecting. A failed lock request leaves the connection open.
- When the desktop takes over, CrossDesk refreshes the display list and uses the XRandR output name to keep the selected screen when possible. You can select monitors that were connected at sign-in but enabled only after sign-in. If the selected screen disconnects, CrossDesk switches to the first available screen. Video and input pause if all screens become unavailable and resume when a screen returns. Monitors plugged in during the connection may require a reconnect.
- At the login screen and during the handoff, all ID controllers share one screen. You can switch screens again when only one ID controller remains.
- The background service runs as the bound user and keeps the device identity and connection. The greeter and desktop each handle capture and input for their own session. The display manager account never receives the device key or connection password. The temporary profile in `/run` is removed when the service exits. CrossDesk does not save the Linux sign-in password.

**Troubleshooting**

If the host stays offline, check over SSH while the sign-in screen is visible. Replace `lightdm` with the actual greeter account.

```bash
loginctl show-session "$(loginctl show-seat seat0 -p ActiveSession --value)" \
  -p Name -p Class -p Type -p Active -p Remote -p Display
sudo journalctl -u crossdesk-x11-login@lightdm.service -u 'crossdesk-x11-profile@*.service' -b
```

Expect `Class=greeter`, `Type=x11`, `Active=yes`, `Remote=no` and a local `Display` such as `:0`. Missing display numbers, inaccessible dynamic authorization paths, Wayland greeters and pre-boot disk decryption are unsupported.

Administrators who provisioned a separate device with `sudo crossdesk-x11-login lightdm enable` can keep that configuration. Upgrades preserve its separate ID and password. To switch to the desktop ID, run `sudo crossdesk-x11-login lightdm disable`, then re-enable Auto Start in the desktop app.

## Unlock Linux when connecting

Update both desktop clients. The Linux host must have an existing local GNOME session managed by GDM. Select **Remember password** on the controller. A foreground control connection to the locked desktop prompts for the Linux account password. Select **Sign in automatically next time** to save it in the controller’s system credential store after GDM authenticates the account and the desktop unlocks. The saved password applies to that device and account.

View-only connections and background DeskHub previews do not trigger an unlock. Complete additional authentication, such as a one-time code, on the system sign-in screen. Automatic unlock does not cover initial sign-in after boot, virtual desktops or other desktop environments.

<a id="power-management"></a>

## Remote power management

Under **Recent connections**, click **…** on a saved device and hover over **Power management**. Choose **Restart** or **Shut down** from the menu on the right. You can also open power management from the device card in DeskHub. View-only sessions disable restart and shutdown. The current version hides [Wake on LAN](#wake-on-lan).

1. On the target computer, open **Settings → General → Power management → Manage**, turn on **Allow remote shutdown and restart** and save. This setting starts off, including when upgrading from device-specific grants. It cannot be enabled during incoming remote control.
2. On the controller, open the target’s **Power management** menu and choose **Restart** or **Shut down**. Check the target and action, save your work and make sure you can turn the computer back on.
3. When you confirm the action, CrossDesk uses the saved connection password. If the password is missing, unreadable or incorrect, enter the permanent password for this connection in the field that appears and confirm. Temporary passwords are unavailable.

Anyone with the current permanent connection password can use these actions when enabled. If the target restricts control to [trusted devices](#trusted-devices), the controller must also be trusted. Turn off the power setting to revoke access or change the relevant password to invalidate the old one.

CrossDesk checks signatures automatically and remembers the target’s identity. No manual pairing is needed. For an older IP record without an identity, connect directly once with the permanent password. If the identity changes, verify the target before removing its outdated history entry and connecting again.

ID mode requires both devices online on the same signaling service that supports power routing. Direct mode uses a short encrypted connection on the existing LAN port without a cloud ID. Neither requires an active desktop stream. Supported targets include Windows desktops, service-managed Windows hosts and Linux desktops with noninteractive system power permissions. macOS targets are unavailable.

On installed Windows builds, **Allow remote shutdown and restart** controls both the desktop app and the background service. With [autostart](#windows-service) enabled and the service online, you can also restart or shut down the computer before Windows sign-in. Turn off the switch and save to disable new requests in both modes. Exiting from the system tray stops the service until you reopen CrossDesk or boot the computer again.

Update the app and service together on the target. If you previously enabled power management only for the desktop, turn it on and save once locally to grant access for the whole computer.

**Accepted by OS** confirms submission. After a restart request, the controller waits for three consecutive offline checks, then three consecutive online checks and a matching device identity before reporting the device back online. A network interruption can cause the same sequence of events. To reconnect, start a connection manually.

The controller monitors a restart for up to three minutes. A short outage or an unstable network may cause observation to time out. Check the device before retrying a timed-out or unknown result. Stopping observation cannot undo a submission.

For multiple devices use **DeskHub → More → Power management**. Review the device list and the reasons for any skipped devices before confirming. Batches require saved credentials, accept up to 32 devices and submit up to four requests at a time. Confirmation expires after 60 seconds. Closing the batch dialog stops further submissions.

<a id="wake-on-lan"></a>

## Wake on LAN for Windows

**Wake on LAN is hidden in the current version.** The device menu on desktop, Android, iOS and HarmonyOS mobile clients has no wake command. **Keep computer awake** only prevents idle sleep. Before shutting down a computer remotely, make sure you have another way to turn it back on.

<details>
<summary>Setup for versions that show Wake on LAN</summary>

First test wake from sleep while both computers are on the same local network. Windows supports waking from S3 sleep or explicit S4 hibernation. Some firmware also supports wake after shutdown. Windows does not guarantee wake from Fast Startup shutdown or S5. The adapter must remain powered. See [Microsoft’s power state guide](https://learn.microsoft.com/windows/win32/power/system-power-states).

1. Prefer wired Ethernet. Enable Wake on LAN in the BIOS/UEFI and Wake on Magic Packet in the adapter driver. Follow the manufacturer's guidance on wake permissions, ErP and Fast Startup. Wi-Fi wake depends on the hardware and driver.
2. On Windows, open **Settings → General → Power management → Manage → Wake on LAN**. Choose the physical adapter. The checks for driver settings, Fast Startup and autostart are read-only. They cannot confirm firmware support. Enable [autostart](#windows-service) in an installed build for access before sign-in.
3. Optionally enable sharing and save. Connected, authorized controllers can receive the selected MAC and IPv4. Each controller saves the first offer locally. Turning off sharing leaves previously saved details on those computers. You can also enter the details manually.

**Local wake** works from a desktop controller on the same broadcast subnet. Open **Recent connections → outgoing device card → … → Power management → Wake on LAN**. Verify the MAC and IPv4, leave the relay ID blank and click **Wake on LAN**. Direct IP records support local wake only. Review saved addresses after a network change.

**On Android, iOS and HarmonyOS phones and tablets**, open **Recent connections → … → Wake on LAN** on the target card. Reconnect once after enabling adapter sharing on Windows to fill in missing details. Existing addresses are preserved. Deleting a record removes its wake settings.

- For local wake, join the target’s Wi-Fi network, check the MAC and IPv4 and leave the relay ID blank. On iPhone or iPad, allow Local Network access. Local broadcast also requires an app signed with the [Apple multicast entitlement](https://developer.apple.com/documentation/technotes/tn3179-understanding-local-network-privacy). A desktop relay works without this entitlement.
- For remote wake, use the nine-digit ID record. Copy **Settings → This device’s pairing info** and authorize the phone on the relay as described below. Enter only the relay ID on the phone. Both address fields can stay blank. Update the signaling server and the relay desktop client together.
- Tap **Wake on LAN**. Keep the app in the foreground. Dismissing the dialog or moving to the background ends the wait. Mobile apps initiate requests. Online desktops act as relays.

**Remote wake** requires a signaling server that supports wake requests. Use the same service for all three devices. Both the controller and the relay need an ID connection record for the target. The relay must be on the target’s subnet with the desktop app signed in and running, optionally in the tray.

1. On the relay, [add the controller as a trusted device](#trusted-devices) and verify its ID and fingerprint. Open **Wake on LAN** on the target’s card, verify the target MAC and IPv4, enable **Relay wake requests for this device**, enter the authorized controller ID and save. Each target allows one controller.
2. On the controller, open **Wake on LAN** for that target. On desktop, keep the relay switch off. Enter the relay computer’s ID in **Relay ID**. Click **Wake on LAN**. The relay uses its locally approved adapter details. The relay registers the target ID, controller ID and approved pairing public key with the signaling server. The server checks signatures and routes requests and receipts without requiring the MAC, LAN address or a public UDP port.
3. To revoke the grant, turn off relaying on that target’s card and save, or delete the outgoing record on the relay. Removing controller trust also blocks its requests.

A sent packet only confirms transmission. The controller waits up to 120 seconds for a fresh ID presence update or for the saved direct TCP endpoint to accept connections. Once the device is online, connect manually. Cancelling stops the wait. If the relay is unavailable, check the server version, clocks, trust and relay status.

</details>

<a id="windows-service"></a>

## Windows lock screens and sign-in

Windows selects the screen capture method automatically. When no monitor is attached, CrossDesk tries to prepare a virtual display. See the [Windows headless troubleshooting entry](FAQ.md#english) if resolution or frame rate is limited.

**CrossDesk Service** (`CrossDeskService`) reports protected desktop states and forwards `Ctrl+Alt+Del`, keyboard, and mouse input on lock screens, sign-in screens, credential prompts, and secure desktops.

The installer registers an on-demand service by default. CrossDesk tries to start it on launch. Unless unattended mode is enabled, the service exits when no local CrossDesk client is running. Portable builds offer service installation in the prompt or **Settings → Lock Screen Service**, with administrator privileges.

In installed Windows Release builds, **Auto Start** enables remote access before sign-in using the selected connection mode. After sign-in, the client starts in the system tray. Existing connections stay active. Turning this off disables unattended startup. **Enable Daemon** separately controls recovery after an interface crash. Portable and Debug builds do not offer unattended Auto Start.

If Auto Start was enabled in the old version, the upgrade configures unattended access with the existing device ID, password, and paired devices. If the old credentials need conversion, the client finishes setup the next time it runs. A newer setting that explicitly disabled unattended startup takes precedence.

### Unlock Windows when connecting

You can connect from a desktop, Android, iOS, iPadOS or HarmonyOS mobile device. Update both clients and use the installer matching the Windows host’s system architecture. Select **Remember password** when connecting from the controller. If the Windows desktop is locked, the control window asks for the remote Windows account password. If the host has a Windows Hello PIN, select **Use PIN on the Windows sign-in screen**. Enter the PIN on the remote sign-in screen. If Windows is asking for a password, choose **Sign-in options → PIN** first.

Select **Sign in automatically next time** to save the password in the controller’s system credential store after Windows accepts it. Future foreground connections can unlock the same device and Windows account automatically. Saving the CrossDesk connection password alone does not save the Windows password. Unlocked desktops, view-only sessions and background DeskHub connections do not show the prompt. Pairing is only required when the host has enabled its trusted-devices-only connection policy.

On phones and tablets, automatic unlock works for both device ID and direct IP connections while the app is in the foreground. The app stores the Windows password separately from the connection password. If you entered a lock-screen password on the device card before linking a Windows account, tap **Unlock** to confirm it on the next locked connection. Select **Sign in automatically next time** to link the account after Windows accepts the password. A different device or Windows account requires confirmation. If Windows rejects a saved password, the app removes it. Sign in manually on the remote screen for that session. Deleting the recent connection also removes its saved Windows password.

If the local Windows account has no password, select **This account has no password** and click **Unlock**. Select **Sign in automatically next time** to try this automatically on future connections. On desktop and mobile controllers, you can also select this option under **… → Edit lock-screen password** on the recent device card. Confirm it the next time you connect to the locked desktop. CrossDesk remembers the choice only after Windows accepts it. If Windows shows a **Sign in** button, click it on the remote screen. This option leaves both the Windows password and the CrossDesk connection password unchanged.

<a id="windows-service-development-update"></a>

### Updating the service in a manual deployment

After moving the complete application folder, open `CrossDesk.exe` from its new location. If the installed build uses a shared device ID and the service still points to the old folder, the client shows the new service path. Confirm the repair to continue using the same ID and pairings. For a portable build, move the `data` folder with the executables. If you use its lock-screen service, select **Repair** when prompted.

You can also update the service manually if lock-screen input fails and the log shows `Secure desktop text injection failed: error=unknown_command`. Open an **administrator PowerShell** in the complete new build directory containing `CrossDesk.exe`, `crossdesk_service.exe` and `crossdesk_session_helper.exe`, then run:

```powershell
$repair = Start-Process .\CrossDesk.exe -ArgumentList '--service-repair' -Wait -PassThru
if ($repair.ExitCode -ne 0) {
    throw "CrossDesk service repair failed ($($repair.ExitCode))"
}
```

Remote control may briefly disconnect while the service restarts. Reconnect and test text input on both the ordinary desktop and lock screen. Keep this build directory in place because the service now uses its binaries. Reinstall the complete installer package to return to the installed release's service registration.

If Auto Start is enabled, open the installed client from the new folder after repairing the service to update the current user's existing login task.

### Remote access before Windows sign-in

Enable **Settings → Auto Start** and save to use your selected connection mode before and after sign-in. The same feature can be enabled from an **administrator PowerShell** in the complete installation directory. Close the ordinary client before first enabling it through the CLI, or use the running client's settings switch:

```powershell
.\CrossDesk.exe --unattended-enable
# Show the shared device ID, password, online state, and current hosting mode
.\CrossDesk.exe --unattended-status
```

For ID access, use the returned `device_id` and `password`. For direct IP access, use the IP address, port and direct IP password shown in the client. Password changes, device identity keys, and trusted-device records are shared between hosting modes. Re-enabling reuses this identity instead of creating a new ID. Self-hosted server root certificates must be trusted in the Local Computer certificate store.

Once enabled, the service starts with Windows without automatic sign-in or saved Windows login passwords. After sign-in, open CrossDesk from its system tray icon. If the icon is hidden, expand the arrow next to the clock. Choosing **Exit** in the tray disconnects remote sessions and stops the client, unattended host, and Windows service. Auto Start stays enabled. Opening CrossDesk again or restarting Windows starts the service again. Signing out, switching users, restarting the service, or losing the network can interrupt the connection.

For device ID connections, the background host keeps a session established before sign-in, so you can sign in and continue controlling the desktop in that session. Once the desktop client is ready, new connections use the same ID and password. The desktop client sends and receives their media, clipboard and files directly. When Auto Start is off, opening the desktop client manually still uses the original device identity.

Incoming connections appear in the current Windows user’s recent history. A connection established before sign-in is recorded with its original start time if it is still active when the desktop client starts.

Before sign-in, video, input, monitor switching, and secure-desktop controls are available. Audio, files, clipboard, and privacy screen require the user to sign in and run the CrossDesk interface. Shared identity is in `%ProgramData%\CrossDeskUnattended`, accessible to administrators and SYSTEM. The unattended host writes logs to `CrossDesk\logs\unattended` under the SYSTEM account’s local AppData directory.

Without a physical monitor, the unattended host attempts to prepare a virtual display before accepting connections, preferring a previously recorded resolution and using 1920 × 1080 when no valid record exists. These temporary modes do not overwrite persistent Windows display configuration. Once a physical display is stable, the temporary virtual display is released while preserving the remote stream index.

```powershell
# Stop the unattended host and restore on-demand service startup
.\CrossDesk.exe --unattended-disable
```

Turning off **Auto Start** disables unattended mode; CLI enable/disable operations are also reflected in the switch. Disabling or uninstalling the service alone retains the machine identity. The optional data removal checkbox in the Windows uninstaller deletes the machine device ID and its local access password, trusted devices, settings and connection history for the current user, and application and service logs. Remote connection and lock-screen passwords saved in Windows Credential Manager may remain. After a clean uninstall, a fresh registration assigns a new device ID and password. The checkbox is clear by default. Silent uninstalls also retain this data.

If your self-hosted server rejects the saved device ID, select **Reconnect** in the status bar. You can retry the saved ID or select **Register a new device ID**. After registration succeeds, the client saves the new ID and password assigned by that server. Controllers must use them for subsequent connections. When the background host owns signaling, it processes the request.

<details>
<summary>Manual deployment and service commands</summary>

Keep the complete installation directory. For manual deployment, place `CrossDesk.exe`, `crossdesk_service.exe`, `crossdesk_session_helper.exe`, and all `.dll` files from the same build together. Open an administrator PowerShell in that directory and run the commands you need:

```powershell
.\CrossDesk.exe --service-install
.\CrossDesk.exe --service-start
.\CrossDesk.exe --service-status
.\CrossDesk.exe --service-ping
# Stop or uninstall the service
.\CrossDesk.exe --service-stop
.\CrossDesk.exe --service-uninstall
```

</details>

If **Remote Windows service unavailable** appears, check installation and service status on the host. Ordinary desktop connections remain available, while control of protected screens is limited.

<a id="self-hosting"></a>

## Self-hosting

Host your own signaling and TURN services, then enter their connection details under **☰ → Settings → General → Signaling server**. Enable the same server configuration on both the controller and host.

- [Self-hosting guide](SELF_HOSTING_EN.md): current Compose deployment, client settings, certificate trust, and troubleshooting.
- [CrossDesk Server](https://github.com/kunkundi/crossdesk-server): server source and release configuration.
- [CrossDesk Web Client](https://github.com/kunkundi/crossdesk-web-client): browser source and deployment instructions.
