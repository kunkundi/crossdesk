# Linux 无头运行

[返回 README](README_ZH.md) · [English](HEADLESS_EN.md)

无显示器的 Linux 主机可复用已有 X11 桌面，也可通过 Xvfb 创建独立虚拟桌面。画面采集、键鼠、光标和剪贴板使用同一个显示会话。

先按希望看到的桌面选择方式：

- 如需操作 [X11 登录界面](USER_GUIDE.md#linux-x11-login)，请开启 **开机自启**。
- **已有桌面和打开的应用：** 按下节正常启动。
- **服务器上的独立桌面：** 使用 [创建独立虚拟桌面](#创建独立虚拟桌面)。
- **关闭终端后继续运行：** 查看 [后台运行](#后台运行)。

普通版与虚拟桌面版 DEB 的选择见 [安装指南](USER_GUIDE.md#installation)。无头模式用于让这台 Linux 电脑被远程访问；要在终端控制另一台电脑，请使用 [CLI](../apps/cli/README.md)。

## 保留原来的 Ubuntu 桌面和应用

正常打开 CrossDesk 即可，程序会自动发现并选择当前用户的已有桌面，保留 Dock、任务栏、壁纸和已打开应用。无需知道 `:0`、`:10` 等显示编号，也无需设置 `DISPLAY`：

```bash
# 安装包
crossdesk
# 源码构建
xmake r crossdesk
```

多个可用桌面同时存在时也会自动选择：优先启动环境中的桌面，其次是当前登录会话、系统标记的活动主桌面、其他活动桌面和仍在线的桌面。没有系统会话信息或优先级相同时，按稳定的显示顺序选择，避免每次启动切到不同桌面。失效会话与没有窗口管理器的空白 Xvfb 不会作为已有桌面选中。

复用已有桌面不依赖 Xvfb，也不会在退出 CrossDesk 时结束桌面或其他应用。若原会话已锁屏，远程会先看到系统锁屏界面，需要用该用户的系统密码解锁。

自动发现使用系统登录会话信息和当前用户的 X11 套接字，并验证窗口管理器确实可用。没有 systemd/logind 的发行版仍可自动发现并选择桌面。认证使用现有 `XAUTHORITY`（未设置时使用 Xlib 默认认证位置），必要时尝试当前用户的 GDM 认证文件。不会自动选择其他用户的桌面或登录欢迎界面。

`--headless` 可用于显式触发这套自动选择流程，例如忽略终端里失效的 Wayland 环境变量。`--headless-display` 仅供需要覆盖默认选择的高级使用者或调试使用：

```bash
crossdesk --headless-display :10  # 示例编号，以实际会话为准
```

此覆盖选项只连接指定的已有桌面；无法连接或没有运行窗口管理器时会报错，不会悄悄创建另一块屏幕。

**不要添加 `--headless-size` 或 `--headless-session` 来连接原桌面**：它们用于创建独立 Xvfb。原桌面的分辨率由原来的显示服务管理。

## 命令行控制台

脚本可直接在 shell 中运行 `crossdesk --device-status` 或 `crossdesk --device-help`。设备管理命令和 Windows 共用 [参数、JSON 输出和退出码](COMMAND_LINE.md#windows-和-linux-被控端设备管理)。使用与无头进程相同的用户和可执行文件，在另一个终端运行。

无头模式下，终端只显示设备 ID、连接密码、在线状态和操作结果，常规日志写入文件。在 SSH / 无图形环境下普通启动会自动进入此模式；也可显式启用：

```bash
xmake r crossdesk --headless
```

程序运行后，在同一个终端输入命令并回车：

| 命令 | 作用 |
| --- | --- |
| `status` | 显示本机 ID、当前连接密码和在线状态 |
| `settings` | 打开设置菜单，输入编号或名称修改；`back` 返回 |
| `settings show` | 仅查看设置 |
| `settings set 名称 值` | 直接修改一个设置 |
| `password` | 提示输入新密码；6 位英文字母或数字，输入 `cancel` 取消 |
| `password Ab12Cd` | 直接提交新密码（示例，请自行选择密码） |
| `random` | 生成随机密码并提交修改 |
| `help` | 显示帮助 |
| `quit` | 关闭 CrossDesk；复用模式下不会关闭原桌面 |

设置菜单与 GUI 共用 `config.ini`，每项修改校验通过后立即保存，无需另执行保存命令。输入 `cancel` 放弃正在编辑的值。控制台状态、菜单、密码提示和帮助使用所选界面语言，所有语言共用相同的命令名称。

可选择 `h264`、`h265` 或 `av1`。默认的 `h265` 在双方支持硬件 HEVC 时优先使用 H.265，否则回退到 H.264。选择 `h264` 可固定使用 H.264。升级时，原有的 H.264/H.265 设置会迁移为 `h265`，AV1 保持不变。旧命令中的 `h264/h265` 仍作为 `h265` 的别名。

在 Windows、macOS 和 Linux 上，已协商 H.265 的连接可在硬编无法启动或运行中出错时切换到 Kvazaar 软编，以 H.265 关键帧继续发送。

Linux 上的 H.264 和 H.265 编解码优先使用 VA-API，不可用时，启用 CUDA 的构建会尝试 NVENC 或 NVDEC。H.264 可回退到 OpenH264。若 VA-API 编码报错或单帧耗时达到 1 秒，本次连接将停止使用 VA-API 编码，重连后重新检测。

在启用 CUDA 的 Linux x86-64 构建中，AV1 分别探测 NVENC 编码和 NVDEC 解码能力，缺少对应硬件时使用 SVT-AV1 编码或 dav1d 解码。硬件加速不再提供独立开关，旧配置中的 `hardware_video_codec` 会自动清理。

| 设置名称 | 可选值 / 格式 | 生效方式 |
| --- | --- | --- |
| `language` | `system` / `zh-CN` / `en-US` / `ru-RU` / `zh-Hant` / `ja` / `ko` / `de` / `fr` / `es` / `pt-BR` / `tr` / `he` / `vi` / `ar` | 立即切换控制台和 GUI 语言，下次启动保留 |
| `codec` | `h264` / `h265` / `av1` | 保存后重新连接 |
| `turn` | `off` / `auto` / `udp` / `tcp` / `relay` | 下次远程连接生效。`udp` 和 `tcp` 分别强制用指定协议中继，`relay` 仅使用服务端提供的中继 |
| `network_proxy` | `http://proxy:8080`、`socks5://proxy:1080`、`system` 或 `off` | 通过固定代理连接 ID 服务，并使用经代理的 TCP 中继传输远控数据 |
| `signaling_proxy` | HTTP 代理，例如 `proxy.example:8080`，或 `off` 直连 | 保存后通过所选路径重新连接 ID 服务器 |
| `server_host` | 主机名、IP 或 HTTPS/WSS 信令地址，支持路径和显式端口 | 使用公共服务时可分步填写。自建服务之间请用 `server use` 一次指定完整地址 |
| `server_port` | `1`–`65535` | 同上 |
| `self_hosted` | `on` / `off` | 先配置地址、端口，再开启；保存后重连 |
| `privacy` | `on` / `off` | 默认关闭。开启后，后续远程连接会自动启用隐私屏 |
| `lock_on_disconnect` | `on` / `off` | 默认关闭。开启后，最后一个控制端断开连接时会请求锁定本机，需要桌面支持锁屏 |
| `file_path` | 已存在且可写的绝对目录；`default` 恢复默认 | 后续接收的文件；路径可含空格，无需额外引号 |
| `autostart` | `on` / `off` | 下次图形桌面登录时启动；不等于系统服务开机启动 |
| `daemon` | `on` / `off` | 普通模式下次启动生效；无头控制台仍保持前台 |
| `keep_awake` | `off` / `ac` / `always` | 无人连接时防止系统因空闲进入睡眠。默认关闭，`ac` 仅在接通电源时生效，`always` 也适用于电池供电。屏幕仍可自动关闭 |

例如，在运行中的控制台输入：

```text
settings
1
en-US
back
settings set codec av1
settings set file_path /home/user/Received Files
```

输入 `server list` 列出已保存的服务器，使用 `server use rd.example.com:443/team` 保存并切换，或用 `server use public` 切回公共服务。`server status` 显示切换状态，不输出密码。使用 `server cancel` 取消切换。升级后按提示核对旧 ID 与端点，详见[身份确认](SELF_HOSTING.md#从旧版本升级)。

存在远程会话（含正在连接的会话）或尚未完成的密码修改时，连接相关设置会被拒绝，避免中断会话。修改服务器地址和端口前，应先结束远程会话。切换自托管可能切换到该服务器对应的 ID 和密码，以重新连接后的 `status` 为准。画质和帧率由控制端管理，Linux 无头模式采用 X11 采集，这些不提供额外的全局修改入口。

修改密码需要连接到信令服务器。控制台会显示提交、确认和重新连接的结果；仅在服务器确认后采用新密码，并沿用 GUI 的凭据持久化与超时恢复流程。离线、密码格式错误或修改尚未完成时，会给出明确提示。密码修改会触发重新连接。

启动时终端会显示 CrossDesk 日志路径。启动和桌面选择记录在 `crossdesk.log`，传输记录在 `minirtc.log`。两者按 5 MiB 轮转，各保留最多 3 份备份，重启后继续使用同一组文件。设备 ID 和密码直接显示在交互终端。非交互运行（例如 systemd 或重定向输出）时会隐藏明文密码，标准输入关闭后服务继续运行。

交互控制台在前台运行，内置 daemon 设置在此模式下不会将进程分离。当前已有旧版本进程时，需要退出旧实例后启动新版本才能使用控制台。

## 创建独立虚拟桌面

Debian/Ubuntu 的普通版 `crossdesk` 不依赖 Xvfb 或 Xfce，复用已有桌面无需额外安装它们。需要完整独立桌面时，可选择 `crossdesk-virtual-desktop-xfce` 安装包：它包含同一份 CrossDesk 程序，并通过 APT 强依赖安装 Xvfb、Xfce 和 D-Bus 会话工具（`--no-install-recommends` 也不会跳过）。这些组件由系统软件源提供，安装包不是完整的离线桌面环境。

两个包只能安装一个。先退出 CrossDesk，使用 `sudo apt install ./所选安装包.deb`（Arch Linux 使用 `sudo pacman -U ./所选安装包.pkg.tar.zst`）升级或切换版本，再启动程序，原有用户配置会保留。安装与切换不会自动启动虚拟会话、修改默认桌面或删除此前安装的 Xfce。更新下载按已安装的包类型选择；若对应下载尚未发布或元数据不完整，会打开 Releases 列表供选择，不会自动改用另一种包。

原来没有图形会话，或者希望单独开一套桌面时，可启动独立 Xfce 会话。Ubuntu / Debian 示例（虚拟桌面版已包含这些依赖；普通版和源码运行用户按需安装）：

```bash
sudo apt install xvfb xfce4 dbus
crossdesk --headless-size 1920x1080 --headless-session startxfce4
```

使用 **画面设置 → 分辨率 → 跟随控制端窗口** 时，CrossDesk 可在自建的 Xvfb 桌面上临时匹配视频区尺寸。`--headless-size` 决定初始尺寸和匹配上限。例如，上限为 1920×1080 时，1366×758 的视频区可直接匹配，2160×1440 的视频区会按比例匹配到 1620×1080。最后一个控制端断开后，桌面恢复到首次调整前的分辨率。

默认分辨率为 1920×1080，宽高必须是 320–8192 范围内的偶数。`--headless-session` 接收一个可执行程序名称或路径，通过独立的 `dbus-run-session` 启动。需要参数时，创建可执行脚本，在脚本中用 `exec` 启动桌面或窗口管理器。

仅做画面采集调试时，可以明确启动裸 Xvfb：

```bash
sudo apt install xvfb
crossdesk --headless-session none
```

裸 Xvfb 只提供屏幕，**不会生成 Dock、任务栏或原来的应用窗口**。只使用 `--headless-size` 而未指定桌面会话也属于这一情况，启动诊断日志会记录提示。此前“只看到 CrossDesk，其余一片黑”就是因为进入了这种独立裸显示。

## 自动选择与限制

- 普通图形启动继续使用现有 `DISPLAY` 或 Wayland 会话。X11 没有活动 RandR 输出或没有 RandR 扩展时，采集可用的根窗口。
- `--headless`，或没有可连接的 `DISPLAY` 且未设置 Wayland 环境时，会先自动选择已有 X11 桌面，再回退到独立 Xvfb；没有桌面环境时，回退的裸 Xvfb 会明确提示其不包含 Dock 和原应用。
- `--headless-display` 与 `--headless-size` / `--headless-session` 不能混用。
- `--no-headless` 禁用自动发现和回退；`--headless-help` 查看命令说明。
- 不会在显示会话之间迁移应用，也不会把运行中的会话自动切换到另一块屏幕。物理会话已经失效时，另建 Xvfb 无法恢复其应用。

## 后台运行

创建独立 Xvfb 时，在前台保留一个管理进程，监控 Xvfb、桌面会话和 CrossDesk。退出程序、发送 SIGINT / SIGTERM / SIGHUP，或任一受监控进程退出时，会清理该次会话的子进程与临时认证文件。显示编号由 Xvfb 自动分配，避免占用已有显示；TCP 监听关闭，X11 连接使用随机认证 cookie，认证文件仅当前用户可读。

启动诊断日志会记录 `DISPLAY` 和 `XAUTHORITY` 路径；在同一用户的终端设置这两个变量后，可以将其他应用启动到虚拟桌面。认证文件会随会话退出被删除。

需要开机后保持服务，可创建用户级 systemd 单元 `~/.config/systemd/user/crossdesk-headless.service`，并将 `ExecStart` 改为实际程序路径：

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

需要复用原桌面的服务应将 `ExecStart` 改为 `/usr/bin/crossdesk`（自动发现和选择；确保已有图形会话登录）。如需在用户未登录时运行用户服务，管理员需为该用户启用 linger：`sudo loginctl enable-linger 用户名`。独立 Xvfb 模式下内置 daemon 选项不会生效；systemd 负责重启整个虚拟桌面。停止该模式会结束虚拟桌面中的应用，请先保存工作。

## 运行限制

虚拟显示的 GUI 使用软件渲染，画面走 X11 → NV12 采集。视频编码仍遵循 CrossDesk 设置和本机编码器能力。声音依赖当前用户可用的音频服务；Xvfb 本身不提供虚拟声卡。此实现针对 Linux；Windows 无显示器支持见 [常见问题](FAQ.md)。
