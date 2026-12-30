# 常见问题 / FAQ

[返回 README](README_ZH.md) · [English](#english)

## 未连接服务器，或提示 TLS 证书错误

先确认网络可用、两端使用预期的服务器配置。自托管环境检查信令端口、证书有效期、主机名匹配和系统信任；详见 [自托管指南](SELF_HOSTING.md)。这一步解决后，再排查远程设备和 P2P 连接。

## 已连接服务器，但远程设备离线

确认被控端 CrossDesk 仍在运行，双方连接同一个信令服务，并重新复制被控端当前的本机 ID。切换服务器后，原来的 ID 和连接记录可能不再适用。

## 对等连接失败

默认连接策略已允许 TURN 中继回退。可在 **☰ → 设置** 中开启 **强制中继连接**，保存后重新连接以排查直连问题。自托管用户还需检查 Coturn 是否正常运行，以及中继端口 TCP/UDP、媒体端口范围 UDP 是否放通。

公共服务的兼容性变更也会影响旧客户端；请核对 [Release 说明](https://github.com/kunkundi/crossdesk/releases)，尽量让两端使用兼容的近期版本。

## 已连接，一直显示“画面接收中”

桌面端通过 ID 连接时，如果远端仍有响应，但前台窗口连续 15 秒没有显示首帧，可以点 **重新连接**。也可以继续等待，首帧到达后提示会自动消失。

如果反复出现，记下时间，导出两端的诊断日志。主控端 `crossdesk.log` 中的 `Remote stream waiting for first frame` 会记录当前路径和收包情况。当 `recent_report=true` 时，`video_rtp=0` 表示最近一次统计尚未记录视频包，可对照被控端的采集和编码日志。若 `video_rtp` 大于零而 `decoded=0x0`，还需检查关键帧是否完整、解码是否成功。分享日志前请遮盖设备 ID 和网络地址。

## Mac mini 没有接显示器，如何远程连接？

在已登录的 Mac 上为 CrossDesk 授予录屏权限。「设置」中的「未连接显示器时自动创建虚拟屏」默认开启。只剩 macOS 占位屏或没有显示器时，CrossDesk 会创建 **CrossDesk Virtual Display**，默认分辨率为 1920×1080。连接后，可在控制栏的「设置 → 分辨率」中切换到 2560×1440 或 3840×2160（4K）。已有实体显示器或 Snug 虚拟屏时，CrossDesk 使用现有屏幕。无屏时断开连接会保留虚拟屏供下次连接。接回显示器或关闭该设置后，CrossDesk 会在空闲时撤掉自己创建的屏幕。

## macOS 有连接但黑屏，或无法操作键鼠

### Mac 作为控制端，工具栏正常但远程画面全黑

当 Slint 无法提供可叠加视频的 Metal 图层时，CrossDesk 会自动改用 CPU 处理视频帧，在窗口内直接绘制，并在日志中记录回退。如果仍然黑屏，从菜单栏彻底退出 CrossDesk，在终端运行以下命令，让界面和视频都使用软件渲染。

```bash
SLINT_BACKEND=winit-software CROSSDESK_MACOS_VIDEO_RENDERER=software /Applications/CrossDesk.app/Contents/MacOS/CrossDesk
```

如需单独排查 VideoToolbox 原生纹理，退出后运行下面的命令。有可用的 Metal 图层时，CrossDesk 会通过 CPU 拷贝并上传 NV12 帧，再由 Metal 绘制。两条命令都只影响本次启动，正常重新打开应用即可恢复原设置。

```bash
CROSSDESK_MACOS_VIDEO_RENDERER=cpu-upload /Applications/CrossDesk.app/Contents/MacOS/CrossDesk
```

### Mac 作为被控端，无法共享屏幕或操作键鼠

在“系统设置 → 隐私与安全性”中检查 CrossDesk 的屏幕录制与辅助功能权限。更换应用位置或签名、更新开发构建后，可能需要重新授权并重启应用。

同一团队正式签名且应用标识与签名要求兼容的版本，正常升级通常可以沿用权限。从未签名或 ad-hoc 旧版升级后，退出旧版并启动新版，新版会在后台处理当前用户的辅助功能和录屏权限迁移，再引导重新授权。每项权限的完成状态会单独保存。

迁移失败或中断时，打开“设置 → 系统权限”，点击“重试权限迁移”。也可选择“稍后”继续使用客户端，受影响的被控功能在授权后启用。若系统设置仍显示已授权但功能异常，彻底退出 CrossDesk，在对应权限列表中移除旧条目后重新添加 `/Applications/CrossDesk.app`，再启动应用。

问题仍存在时，再次退出 CrossDesk，在当前登录用户的终端中仅执行与故障对应的一条命令，重置 CrossDesk 的该项授权。

```bash
# 录屏权限异常
tccutil reset ScreenCapture cn.crossdesk.app
# 辅助功能权限异常
tccutil reset Accessibility cn.crossdesk.app
```

执行后重新启动 CrossDesk，按提示在系统设置中授权。仍有旧路径或旧版本条目时，可在对应权限列表中移除旧条目后重新添加当前应用。

## 会话工具栏里没有麦克风，或被控电脑录不到声音

- **没有麦克风图标。** 在控制端打开会话工具栏或移动端悬浮菜单，确认已关闭仅观看，且被控电脑和控制端的 CrossDesk 都支持麦克风透传。
- **有图标，但录不到声音。** 在控制端开启麦克风共享，检查默认麦克风的输入电平和录音权限。被控端收到音频后默认会切换系统输入。如果应用没有跟随切换，请手动选择[对应的虚拟麦克风](USER_GUIDE.md#microphone-forwarding)。
- **只想让一个应用使用远端麦克风。** 在被控端的 **设置 → 常规 → 隐私保护** 关闭 **接收远端麦克风时切换系统默认输入** 并保存，然后在该应用中选择虚拟麦克风。
- **被控 Mac 提示虚拟麦克风不可用。** 先到 macOS **系统设置 → 声音 → 输入** 查找 `CrossDesk Microphone`。如果缺少设备，按安装状态处理。[检查被控 Mac 的虚拟麦克风](USER_GUIDE.md#macos-virtual-microphone)

## Linux Wayland 无法捕获画面

Wayland 画面捕获依赖启用了 Wayland 支持的构建、宿主系统 PipeWire 0.3 和桌面门户授权；无法捕获时也可在 X11 会话中对比验证。构建选项见 [Linux 构建说明](BUILD.md#linux)。

## Linux 电脑未连接显示器或没有图形会话

正常启动 CrossDesk 即可自动发现并选择当前用户的已有 X11 桌面，保留原来的 Dock 和应用，无需知道显示编号；多个会话会根据登录状态和活动状态自动选择。只看到 CrossDesk、背景一片黑，通常是创建了未运行桌面环境的裸 Xvfb；请改为复用原桌面。需要独立虚拟桌面时安装 `xvfb xfce4 dbus`，使用 `--headless-size 1920x1080 --headless-session startxfce4`。部署与限制见 [Linux 无头运行](HEADLESS.md)。

## Windows 启动后主窗口只有标题栏，内容区一片白

从系统托盘退出 CrossDesk，用记事本打开安装版的 `%LOCALAPPDATA%\CrossDesk\cache\config.ini`。便携版请打开 `CrossDesk.exe` 旁的 `data\config.ini`。

在 `[Settings]` 下修改或添加 `slint_backend = winit-software`，保存并重启客户端。环境变量 `SLINT_BACKEND` 优先于配置文件，若已设置，请先取消该覆盖。要恢复自动选择，将配置值改回 `auto` 并重启客户端。

## Windows 锁屏后无法操作

在被控电脑检查 CrossDesk Service 是否安装、是否运行，并保持 CrossDesk 客户端运行。便携版可在“设置 → 锁屏控制服务”安装。服务状态检查命令见 [Windows 服务说明](README_ZH.md#windows-service)。

“断开连接后自动锁屏”可用不代表锁屏控制服务可用：锁屏由客户端调用系统功能，输入登录密码则需要服务。若 Android 手机能看到登录界面但输入法无法输入，可在远程键盘中切换到 **电脑键盘**，对比数字、字母与回车是否有效；反馈时注明两端版本、安装版或便携版，以及两种键盘的表现。

若电脑键盘可用而手机系统输入法不可用，请用完整 Windows 安装包更新被控电脑，使客户端、服务和会话辅助程序来自同一版本。只更新手机端或替换 `CrossDesk.exe` 可能仍使用旧服务。

若日志出现 `Secure desktop text injection failed: error=unknown_command`，通常表示服务与主程序版本不匹配。安装版请用完整安装包修复；自行部署构建的用户按 [Windows 服务更新步骤](USER_GUIDE.md#windows-service-development-update) 更新服务后重连。

## 开启隐私屏后，Windows 任务栏的触摸键盘无法输入

请先更新 Windows 被控端。旧版隐私屏可能拦截系统触摸键盘发送的模拟按键。更新后，点选远端输入框，再从 Windows 任务栏打开触摸键盘即可输入，无需另行设置。

## Windows 被控端用百度输入法时，中文双引号打不出来

先看会话工具栏中的隐私屏是否开启。百度输入法 6.1.13.13 在中文标点模式下会自动补齐一对 `“”`，再把光标移到中间。旧版隐私屏可能拦下输入法生成的这些按键，因此可能出现中文逗号正常、双引号没有上屏的情况。

请先更新 Windows 被控端。如果问题仍然存在，可切换到微软拼音。桌面会话若已启用剪贴板同步，也可在控制端复制 `“”` 后粘贴到远端。如果隐私屏原本就没有开启，请在反馈中注明在哪一端切换了输入法、输入文字的应用和两端 CrossDesk 版本。

## 移动端连接后没有进入隐私屏

Android、iOS 和鸿蒙原生移动端可在悬浮菜单直接开关“隐私屏”，按钮显示电脑确认的状态。开启时会遮住电脑画面并屏蔽本地键鼠。自动开启还需电脑勾选“被连接时开启隐私屏”，并处于支持遮罩的桌面；锁屏、登录界面及尚未附加用户界面的无人值守模式不提供遮罩。

旧客户端可能不提供隐私屏控制，请确认两端已更新且移动端有该入口。若提示失败，查看电脑返回的原因；旧版或 Web 控制端同时在线时可能阻止开启。“断开连接后自动锁屏”是独立功能。允许本机解锁时，可在被控电脑上按“关闭隐私屏”快捷键恢复显示与输入。Windows 默认使用 `Ctrl+Alt+Shift+F12`，可在 **设置 → 快捷键 → 被控端** 中更改。

## 被控 Windows 电脑没有接显示器

CrossDesk 会自动选择可用的采集方式，并尝试使用随 Windows 安装包或便携包提供的虚拟显示器。普通权限运行时，CrossDesk 会优先使用同一安装目录中的 CrossDesk Service 创建虚拟屏。服务不可用或尚未预装驱动时，便携版会请求 Windows 管理员确认。无人值守使用前，建议在本机完成安装和首次授权。

无人值守模式会优先恢复已记录的显示分辨率，没有记录时使用 1920×1080。如果被控端无法启用虚拟显示驱动（VDD），控制端会显示一次提示。此时仍可能进入系统提供的兼容画面，分辨率和帧率会降低。接入真实显示器后重新连接，也可以检查是否恢复正常画面。

安装版和便携版都包含官方签名的 Virtual Display Driver（VDD）。部分 Windows 10 电脑使用 26.12.3 时，即使设备管理器显示驱动正常，也无法挂载虚拟显示器。CrossDesk 在 Windows 10 客户端使用 [24.12.24](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/24.12.24)，在 Windows 11 上继续使用 [26.12.3](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/26.12.3)。两套驱动均按系统架构选择 x64 或 ARM64。原生 32 位 Windows 无法创建 VDD 虚拟屏。安装驱动时，Windows 可能要求确认发布者。

Windows 10 升级时，两个版本同时留在驱动存储中，Windows 可能在切换隐私屏或扩展屏时重新选中 26.12.3。CrossDesk 会先准备兼容驱动，只在确认 26.12.3 由自己安装、所有相关设备均已断开且没有其他应用的设备共用时，才移除冲突的驱动包。若日志出现 `vdd_driver_conflict`，请先断开所有远程连接，再在被控端安装目录以管理员身份运行 `.\CrossDesk.exe --install-display-driver`。若其他软件也使用该驱动，请由管理员协调版本，避免强制删除共享驱动或关闭系统版本校验。

如果设备管理器中的 Virtual Display Driver 报代码 31、驱动包安装失败或用户拒绝管理员授权，CrossDesk 会暂停本次无屏会话的自动重试。遇到其他临时故障时，最多连续尝试 3 次。处理驱动问题后，断开所有控制端再重新连接即可重试。反馈代码 31 时，请附上 Windows 版本和诊断日志。

无屏连接时，CrossDesk 按控制端视频区的像素尺寸选择虚拟屏支持的分辨率。没有完全匹配的尺寸时，会选择接近的档位。默认模式表包含 3440×1440 等超宽屏分辨率。

如果已设置 `VDDPATH`，CrossDesk 会沿用该目录中的驱动配置。未设置时，CrossDesk 会在创建虚拟屏期间提供临时模式表。若 `C:\VirtualDisplayDriver` 已存在，CrossDesk 会临时将系统的 `VDDPATH` 指向单独的目录，创建结束后撤销。原目录中的 `option.txt` 和 `vdd_settings.xml` 保持不变。要让 CrossDesk 使用其中的自定义模式，请将 `VDDPATH` 设为该目录。

从旧版升级后，如果设备管理器里仍有 USB Mobile Monitor Virtual Display，通常无需手动删除。只有确认 VDD 无屏虚拟显示器已接入桌面后，CrossDesk 才会尝试移除有安装记录、与旧版驱动包匹配且没有连接显示器的唯一 usbmmidd 设备。来源不明、存在多个匹配设备或无法确认是否空闲时会保留旧设备。其他设备仍在使用的驱动包也会保留。

卸载安装版时，CrossDesk 会清理自己的软件设备，并尝试移除自己安装的驱动包。若驱动包已由其他软件安装或仍被其他设备占用，则保留。便携版请先结束远程连接，再在程序目录以管理员身份运行 `.\CrossDesk.exe --uninstall-display-driver`。

## 修改密码后连接失败

密码使用 6 位数字或英文字母，区分大小写。ID 模式修改时需连接服务器，等待成功并重新连接后使用新密码；IP 直连使用独立密码，修改成功后立即生效。控制端保存的旧密码需要重新输入。

## 密码正确，仍提示不是可信设备

被控电脑可能开启了“仅允许可信设备控制”。先在控制端复制配对信息，再到被控端的可信名单添加并核对指纹；手机入口为 **设置 → 本机配对信息**。旧客户端、当前终端 CLI 和 MCP 都无法进行此配对。换设备或清除应用数据后可能需要重新配对，详见 [可信设备说明](CONNECTIONS.md#trusted-devices)。

## 收到的文件在哪里

桌面端见 **☰ → 设置 → 文件保存路径**。iOS 收到的文件位于应用的 `Documents/Received`，可从分享入口导出。Android 和鸿蒙通过会话中的保存 / 导出入口保留文件；Android 会在结束会话后清除临时接收文件，请在断开前导出。

## 关闭主窗口后为什么还能连接

关闭主窗口会隐藏窗口，客户端仍在后台运行。需要结束程序时，从系统托盘或 macOS 菜单栏中选择退出。

## Windows 没有安装 CUDA，如何编译

可以先使用 `--USE_CUDA=false` 构建。需要 CUDA 编解码支持时，按 [构建指南](BUILD.md) 安装对应依赖；PowerShell 中设置环境变量应使用 `$env:CUDA_PATH = "实际安装目录"`。

## iOS 构建产物为什么不能直接安装

从 [App Store](https://apps.apple.com/app/id6828859211) 可直接安装。GitHub 构建产物若标为未签名，需要自己的签名才能装到设备上，也可通过 Xcode 签名运行。见 [iOS 构建要求](../apps/ios/README.md)。

---

<a id="english"></a>

## English

[Back to README](../README.md)

| Symptom | What to check |
| --- | --- |
| Server disconnected / TLS error | Network access, signaling endpoint, certificate dates, hostname, and system trust. See [self-hosting](SELF_HOSTING_EN.md). |
| Remote device offline | Keep the host running, connect both sides to the same signaling server, and copy its current ID again. |
| P2P connection failed | The default connection policy already allows TURN relay fallback. Enable Force Relay in Settings, save, and reconnect to troubleshoot direct connections. For self-hosting, check Coturn and relay/media firewall ports. Review [release compatibility notes](https://github.com/kunkundi/crossdesk/releases). |
| Connected but still waiting for the remote screen | In a foreground desktop ID session, you can reconnect after 15 seconds without a first frame or keep waiting while the host responds. If this recurs, compare both devices’ logs for the same time. Look for `Remote stream waiting for first frame` in the controller’s `crossdesk.log`. With `recent_report=true`, `video_rtp=0` means no video packets were counted as of the latest report. If packets arrived but `decoded=0x0`, check keyframe delivery and decoding. Redact device IDs and network addresses before sharing logs. |
| Mac client shows the toolbar but the remote video is black | [Try software video rendering](#mac-client-video-rendering). |
| Black screen / no input on a Mac host | Grant Screen Recording and Accessibility, then reopen the app. Release updates with compatible signing identities normally retain permissions. For migration or stale grants, see [macOS permission repair](#repair-macos-permissions). |
| Microphone icon missing | Open the session toolbar or the mobile floating menu and turn off view-only mode. Both the controller and the desktop host need a version that supports microphone forwarding. |
| Host app receives no microphone audio | Check sharing, input level and microphone permission on the controller. The host normally switches the default input when audio arrives. If the app does not follow the change, [select the virtual microphone](USER_GUIDE_EN.md#microphone-forwarding) in the app. |
| Use the remote microphone in one app only | On the host, turn off **Settings → General → Privacy → Use the remote microphone as default input** and save. Select the virtual microphone in that app. |
| Virtual microphone unavailable on a Mac host | Look for `CrossDesk Microphone` in **System Settings → Sound → Input** on that Mac. [Check the Mac host’s virtual microphone](USER_GUIDE_EN.md#macos-virtual-microphone) |
| No capture on Linux Wayland | Check the Wayland build option, host PipeWire 0.3, and desktop portal permission. Compare with an X11 session. See [Linux build instructions](BUILD_EN.md#linux). |
| Linux host has no monitor or graphical session | Start CrossDesk normally to automatically discover and select your existing desktop, preserving its Dock and apps; no display number is needed. A bare Xvfb shows only CrossDesk on a black background; use an existing session or install Xfce and specify `--headless-session startxfce4`. See [Linux headless operation](HEADLESS_EN.md). |
| Windows shows a title bar above a blank white main window | Quit CrossDesk from the system tray. Open `%LOCALAPPDATA%\CrossDesk\cache\config.ini` (portable builds use `data\config.ini` next to `CrossDesk.exe`). Under `[Settings]`, set `slint_backend = winit-software`, save and restart. The `SLINT_BACKEND` environment variable takes priority. To restore automatic selection, unset it, change the setting back to `auto` and restart. |
| Cannot control a Windows lock screen | Install/start CrossDesk Service and keep the host client running. See [service commands](../README.md#windows-service). |
| Android can connect but cannot type a Windows login password | Locking on disconnect does not verify service availability. Check CrossDesk Service, then compare the phone IME with **Computer keyboard** in the remote keyboard panel. Include both client versions, installer/portable edition, and both keyboard results in the report. |
| Windows touch keyboard opens but cannot type in privacy mode | Update CrossDesk on the Windows host. Older versions may block simulated keystrokes from the touch keyboard. Select the remote text field, then open the touch keyboard from the Windows taskbar. |
| Chinese double quotes disappear with Baidu Pinyin on a Windows host | Update CrossDesk on the Windows host. In privacy mode, older versions may block the keystrokes Baidu Pinyin 6.1.13.13 generates to complete paired quotes. To keep the screen private, switch to Microsoft Pinyin on the host or paste the quotes if clipboard sync is already enabled. If the privacy screen was off, report which computer switched input methods, the affected app, and both CrossDesk versions. |
| Privacy screen does not activate for a mobile connection | Use **Privacy screen** in the native mobile floating menu. Update both clients if the entry is missing. Automatic activation also requires the host setting and a supported user desktop; older or Web controllers connected at the same time may prevent it. Locking on disconnect is separate. |
| Mac host has no monitor attached | In a signed-in session with Screen Recording permission, **Create a virtual display when no monitor is connected** is on by default. When only the macOS placeholder or no output is available, CrossDesk creates a virtual display at 1920×1080. During a connection, select **Settings → Resolution** in the control bar to switch to 2560×1440 or 3840×2160 (4K). CrossDesk reuses existing displays, including Snug. The managed display remains available between connections and is released when idle after a monitor is attached or the setting is disabled. |
| Windows host has no monitor attached | CrossDesk automatically selects a capture method and tries the bundled Virtual Display Driver (VDD) on x64 or ARM64 Windows. A non-elevated client uses the service from the same installation. Without the service or a staged driver, the portable edition requests local administrator approval. Complete setup locally before unattended use. Unattended mode prefers a saved resolution, otherwise 1920×1080. If the driver is unavailable, resolution and frame rate may be limited. Reconnect after attaching a physical monitor to check recovery. |
| Matching an ultrawide screen on a headless Windows host | CrossDesk matches the video area in pixels to the closest supported mode. Its default list includes 3440×1440. An explicit `VDDPATH` selects the driver's own configuration. If `C:\VirtualDisplayDriver` already exists and `VDDPATH` is unset, CrossDesk temporarily sets the system-wide `VDDPATH` to a separate folder during display creation. It leaves the original files intact. To use custom modes from that folder, set `VDDPATH` to `C:\VirtualDisplayDriver`. |
| USB Mobile Monitor Virtual Display still appears after an upgrade | You can leave it installed. Once VDD is ready, CrossDesk checks its previous installation record and the original driver package. It removes the old adapter only if exactly one matches and no monitor is connected to it. Other devices can keep using a shared driver package. |
| Removing the bundled virtual display driver | Uninstalling CrossDesk removes its software devices and attempts to remove its own driver package. Pre-existing or in-use packages are kept. For the portable build, end remote sessions and run `.\CrossDesk.exe --uninstall-display-driver` as administrator in the application folder. |
| Saved password no longer works | Use six case-sensitive ASCII letters or digits. ID password changes require a server connection; wait for confirmation. Direct IP has a separate password that applies immediately after a successful change. Enter the new password on the controller. |
| Correct password but device is not trusted | Copy the controller’s pairing information, add it to the host’s trusted list, and compare fingerprints. Mobile: Settings → This device’s pairing info. Older clients, the current terminal CLI and MCP cannot complete this pairing. |
| Cannot find received files | Desktop: Settings → File Save Path. iOS: share from `Documents/Received`. Android / HarmonyOS: use the save/export action. Export Android files before disconnecting, as its temporary received files are cleared when the session ends. |
| Main window closed but app still running | Closing hides the window. Use the tray/menu-bar exit command to quit. |
| Windows build without CUDA | Build with `--USE_CUDA=false`, or follow the [CUDA build instructions](BUILD_EN.md). Use `$env:CUDA_PATH` in PowerShell. |
| iOS artifact cannot be installed directly | Install from the [App Store](https://apps.apple.com/app/id6828859211), or sign the unsigned build yourself. See [iOS installation](../apps/ios/README.md). |

### Mac client video rendering

If Slint has no compatible Metal layer, CrossDesk draws video in the window using CPU pixel buffers and logs the fallback. If the video stays black, quit CrossDesk from the menu bar and run this command in Terminal to use software rendering for both the interface and the video.

```bash
SLINT_BACKEND=winit-software CROSSDESK_MACOS_VIDEO_RENDERER=software /Applications/CrossDesk.app/Contents/MacOS/CrossDesk
```

To isolate native VideoToolbox texture handling, quit the app and try the command below. When a compatible Metal layer is available, CrossDesk copies NV12 frames through the CPU and uploads them to Metal for drawing. Both commands apply to one launch. Reopen the app normally to restore your usual settings.

```bash
CROSSDESK_MACOS_VIDEO_RENDERER=cpu-upload /Applications/CrossDesk.app/Contents/MacOS/CrossDesk
```

### Repair macOS permissions

Release upgrades with compatible signing identities normally retain permissions. After upgrading an unsigned or ad-hoc build, quit the old app and launch the new version. It migrates Accessibility and Screen Recording in the background for the current user, then guides you through authorization. Completion is saved separately for each permission.

For failed or interrupted migrations, open **Settings → System permissions** and choose **Retry migration**. Choose **Later** to continue using the client. Affected host features become available after authorization. If access appears enabled while capture or input still fails, quit CrossDesk, remove the old entry from the affected privacy list, add `/Applications/CrossDesk.app` again, and reopen the app.

If the issue persists, quit CrossDesk and run only the command for the affected permission in the logged-in user's terminal.

```bash
# Screen Recording permission issue
tccutil reset ScreenCapture cn.crossdesk.app
# Accessibility permission issue
tccutil reset Accessibility cn.crossdesk.app
```

Reopen CrossDesk and grant the requested permission in System Settings. If entries for older paths or builds remain, remove the old entry from the affected permission list and add the current app again.

If the issue persists, [open an issue](https://github.com/kunkundi/crossdesk/issues) with both OS versions, client versions, connection mode, and reproduction steps. Remove passwords and private device information from logs or screenshots before sharing them.
