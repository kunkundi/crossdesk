# 被控端命令行与平台限制

[返回文档导航](README.md)

本文介绍在被控电脑本机能执行的操作，以当前源码为准。要从终端连接另一台电脑，请使用 [crossdesk-cli 控制端](../apps/cli/README.md)。

| 要做的事 | Windows 和 Linux 命令行 | macOS | Linux 无头控制台 |
| --- | --- | --- | --- |
| 修改 ID 连接密码 | `--device-set-password`，从标准输入读取新密码 | 在主窗口「本桌面」点击密码旁的铅笔 | `password` 手动输入，或用 `random` 随机生成 |
| 切换自建信令服务器 | `--device-set-server` | 打开「设置 → 常规 → 信令服务器」 | 输入 `server list` 查看列表，用 `server use` 切换 |
| 修改 ID 连接的中继方式 | `--device-set-turn` | 在「设置 → 常规」的网络连接分组修改 | `settings set turn <off\|auto\|udp\|tcp\|relay>` |
| 查看设备 ID 和在线状态 | `--device-status` | 在主窗口查看 | `status` |
| 用脚本检查 Windows 服务 | 仅 Windows 可用，执行 `crossdesk_service.exe --ping` 或 `--status`，从标准输出读取 JSON | 不适用 | 不适用 |

## Windows 和 Linux 被控端设备管理

在被控电脑上执行 `--device-*` 命令。两端使用相同的参数、JSON 格式和退出码。命令只管理 **ID 连接**，不会修改 IP 直连密码、开启无人值守或改变仅 IP 直连策略。

- Windows 使用同一安装目录的 `CrossDesk.exe`。安装版 Release 请使用管理员 PowerShell，便携版请使用运行客户端的 Windows 账户。
- Linux 使用运行客户端的系统用户和同一个 `crossdesk` 可执行文件。在 shell 直接执行命令，无需 `--headless`、`DISPLAY` 或 Wayland 会话。若无头控制台已在运行，请从另一个终端执行。

| 命令 | 作用 | 生效时间 |
| --- | --- | --- |
| `--device-help` | 只读，列出命令和错误码 | 立即 |
| `--device-status` | 只读，查询本机设备 ID、在线状态、当前服务器、中继模式及是否有待确认的改密请求。不会返回密码 | 立即 |
| `--device-set-password` | 从标准输入的第一行读取 6 位英文字母或数字。只接受管道或文件，不接收命令行密码 | 服务器确认且本机保存成功后返回 0，运行中的客户端随后重连 |
| `--device-set-server <host:port[/path]>` | 切换自建信令服务器，例如 `rd.example.com:443/team`。不同服务器使用独立的设备身份 | 切换前验证目标服务器。验证失败保留原配置，成功后运行中的客户端重连 |
| `--device-set-server public` | 切回公共信令服务器 | 同上 |
| `--device-set-turn <off\|auto\|udp\|tcp\|relay>` | 分别为关闭中继、自动、强制 UDP、强制 TCP、仅使用服务端提供的中继 | 保存后下次连接生效 |

客户端运行时，持有设备身份的桌面进程、Linux 无头进程或 Windows 后台主机负责执行命令。启用 Windows 无人值守后请确保后台主机正在运行。普通客户端已退出时，查询读取已保存的状态，改密或切换服务器会按需建立临时信令连接，完成后退出。无需打开窗口或重启电脑。

首次部署时先选定服务器，再设置该服务器上的密码。下面的脚本示例适用于已退出的普通客户端。若客户端正在运行，切换服务器后请先用 `--device-status` 确认 `online` 已恢复为 `true`，再改密。若有远程会话或正在切换配置，请稍后再试。

### Linux Bash 示例

```bash
set -e
crossdesk --device-status
crossdesk --device-set-server rd.example.com:443/team
crossdesk --device-set-turn relay

# 由部署程序从受保护的密码存储提供 new_password。不要开启命令跟踪。
printf '%s\n' "$new_password" | crossdesk --device-set-password
```

### Windows PowerShell 示例

```powershell
$reply = .\CrossDesk.exe --device-status | ConvertFrom-Json -ErrorAction Stop
if (-not $reply.ok) { throw $reply.error }
$reply.data.device_id
$reply.data.online

$reply = .\CrossDesk.exe --device-set-server rd.example.com:443/team | ConvertFrom-Json -ErrorAction Stop
if (-not $reply.ok) { throw $reply.error }

$reply = .\CrossDesk.exe --device-set-turn relay | ConvertFrom-Json -ErrorAction Stop
if (-not $reply.ok) { throw $reply.error }

# 由部署程序从受保护的密码存储提供 $newPassword。不要把密码写进脚本或日志。
$reply = $newPassword | .\CrossDesk.exe --device-set-password | ConvertFrom-Json -ErrorAction Stop
if (-not $reply.ok) { throw $reply.error }
```

### JSON 和退出码

每次调用只向标准输出写入一行 JSON。`code` 与进程退出码一致，成功时 `error` 为 `null`，失败时 `data` 为 `null`。例如查询一台已退出的设备可能得到以下结果。

```json
{"ok":true,"code":0,"error":null,"data":{"device_id":"012345678","online":false,"mode":"stopped","shared":false,"ip_only":false,"password_pending":false,"server":"public","self_hosted":false,"turn":"auto"}}
```

`device_id` 是字符串，尚未注册时为空。`mode` 为 `desktop`、`headless`（Linux 无头进程）、`service`（Windows 后台主机或 [Linux X11 登录界面服务](USER_GUIDE.md#linux-x11-login)）或 `stopped`。`shared` 表示是否使用 Windows 机器共享身份，Linux 始终为 `false`。`online` 表示已连接信令服务器。旧版 `--service-*` 和 `--unattended-*` 命令沿用原有输出和退出码。

| 退出码 | `error` | 含义 |
| --- | --- | --- |
| 0 | `null` | 成功 |
| 1 | `internal_error` | 内部错误 |
| 2 | `invalid_argument` | 参数、服务器地址、中继模式或密码输入无效 |
| 3 | `access_denied` | 权限不足或运行中的程序与当前安装不匹配 |
| 4 | `busy` | 存在会话、其他命令或维护操作 |
| 5 | `offline` | 无法建立连接或提交请求 |
| 6 | `rejected` | 服务器拒绝请求 |
| 7 | `timeout` | 等待超时，操作结果可能尚未确定 |
| 8 | `storage_error` | 无法读取或保存配置或身份 |
| 9 | `confirmation_required` | 旧版自建服务器身份需要在桌面客户端确认归属 |
| 10 | `ip_only` | 仅 IP 直连模式下不能修改 ID 连接设置 |
| 11 | `tls_error` | 服务器证书验证失败 |
| 12 | `recovery_required` | 上次改密尚未完成，请先让客户端连接原服务器并完成恢复 |
| 13 | `host_unavailable` | 无法联系运行中的客户端或后台主机，请检查版本和服务状态 |

改密超时或主机通信中断时，请先检查 `password_pending` 并等待恢复。避免立即重复提交。服务器地址中的查询参数不会出现在返回值中。

## Linux Wayland：GTK 文本输入兼容模式

如果 Android 系统键盘提交的中文在 GNOME Wayland 上没有进入 GTK 输入框，可退出被控端并用 `CROSSDESK_WAYLAND_GTK_TEXT_INPUT=1 crossdesk` 重新启动。此模式通过 RemoteDesktop Portal 发送 `Ctrl+Shift+U` Unicode 输入序列，不读取或覆盖剪贴板，也不会先发送一次键符。它默认关闭；移除环境变量并重启即可恢复默认方式。

目标应用和当前键盘布局必须支持该快捷键和十六进制输入，不保证适用于 Qt/KDE。每次可提交最多 16 KiB 的 UTF-8 文本。较长的文本会逐字输入，断开连接后会在字符边界停止。提交前应松开本地和远程按键。首次使用时，可在空白输入框中验证输入结果。

## Linux 无头控制台

无头模式只提供 ID 连接。如果主机已设为「仅 IP 直连」，程序会在进入控制台前退出。请先在桌面设置中切换到「仅 ID 连接」或「ID/IP 双模式」。双模式下，无头控制台也只查看和修改 ID 连接密码，IP 直连密码由普通桌面客户端单独管理。

以运行 CrossDesk 的用户执行 `crossdesk --headless`，从源码目录启动则用 `xmake r crossdesk --headless`。等待控制台启动，再在**同一个终端**输入下表中的命令。直接执行 `crossdesk settings set …` 无法修改设置。

| 控制台命令 | 作用 |
| --- | --- |
| `status` | 查看设备 ID、在线状态和当前 ID 连接密码 |
| `settings show` | 查看设置 |
| `server list` / `server status` | 查看服务器列表、当前服务器或切换状态，不显示密码 |
| `server use rd.example.com:443/team` / `server use public` | 保存并切换自建服务器，或切回公共服务 |
| `server reuse <端点> <旧ID>` / `server new <端点> <旧ID>` | 按确认提示使用旧 ID 登录或注册新 ID。仅向签发原 ID 的端点提交旧 ID |
| `server cancel` | 取消当前切换 |
| `settings set server_host <地址>` | 使用公共服务器时预设自建地址 |
| `settings set server_port <端口>` | 使用公共服务器时预设端口，范围为 1–65535 |
| `settings set self_hosted <on\|off>` | 填好地址和端口后用 `on` 启用自建服务器，用 `off` 切回公共服务器 |
| `settings set turn <off\|auto\|udp\|tcp\|relay>` | 选 `relay` 仅使用服务端提供的中继；`udp`、`tcp` 分别固定协议，`auto` 允许直连，`off` 关闭中继。下次远程连接生效 |
| `password` / `random` | 输入 6 位英文字母或数字作为新密码，或生成随机密码，提交给信令服务器 |
| `help` / `quit` | 查看命令或退出程序 |

更改连接设置前，先结束远程会话并等待进行中的密码修改完成。自建服务器之间请使用 `server use` 一次提交完整端点。密码修改收到服务器确认后才会生效，随后客户端重新连接。非交互运行时，状态输出会隐藏明文密码。完整示例见 [Linux 无头控制台说明](HEADLESS.md#命令行控制台)。

## Windows 服务、无人值守和驱动维护

在完整安装目录中打开管理员 PowerShell。安装或修复服务时请保留同一版本的 `CrossDesk.exe`、`crossdesk_service.exe`、`crossdesk_session_helper.exe` 和配套 DLL。部署步骤见 [自行部署时更新 Windows 服务](USER_GUIDE.md#windows-service-development-update)。

### 脚本查询服务

`crossdesk_service.exe --ping` 检查服务是否响应，`--status` 返回运行状态。两者都将 JSON 写到标准输出，服务查询失败时也可能返回退出码 0。脚本应检查响应中的 `ok` 字段。例如：

```powershell
$reply = .\crossdesk_service.exe --ping | ConvertFrom-Json -ErrorAction Stop
if ($reply.ok -ne $true) {
    throw "CrossDesk 服务未响应或查询失败：$($reply.error)"
}
```

`CrossDesk.exe` 的服务和无人值守命令保留标准输出和标准错误各自的重定向。脚本可以通过管道读取结果，也可以将两路输出分别写入文件。

`ping` 成功只表明本机服务能响应请求。要查看无人值守主机的在线状态和连接信息，请在管理员终端运行 `.\CrossDesk.exe --unattended-status`。输出可能含有设备 ID、宿主模式和明文连接密码，请避免记录到部署日志。

### 管理命令

Windows 安装器直接调用 `crossdesk_service.exe --install` 注册服务。它与 `CrossDesk.exe --service-install` 使用相同的注册流程，成功返回 0，失败返回 Windows 错误码。注册不会启动服务，也不会更改开机自启偏好。

如果安装器提示服务注册失败，请记录退出码和安装详情中的失败步骤。安装版还会尝试将结果写入执行安装的账户下的 `%LOCALAPPDATA%\CrossDesk\logs\crossdesk-service-cli.log`。若注册程序未能启动，可能没有这份日志。

| `CrossDesk.exe` 参数 | 作用与条件 |
| --- | --- |
| `--service-help` | 显示服务管理和无人值守参数帮助 |
| `--service-ping` / `--service-status` | 在终端查看服务响应或运行状态，脚本查询见上例 |
| `--service-install` / `--service-repair` | 安装服务，或更新服务路径并重启 |
| `--service-start` / `--service-stop` | 启动或停止服务。停止或重启服务可能中断远程连接 |
| `--service-uninstall` | 卸载服务，保留机器身份 |
| `--service-sas` | 请求服务发送安全注意序列（Ctrl+Alt+Del） |
| `--install-display-driver [--silent]` / `--install-audio-driver` | 预装 VDD 虚拟显示驱动或安装 VB-CABLE 音频驱动，要求管理员权限。仅 VDD 支持 `--silent` |
| `--uninstall-display-driver` | 清理 CrossDesk 创建的虚拟显示设备及由它安装且不再被占用的 VDD 驱动包，要求管理员权限 |
| `--unattended-enable` | 仅 Windows 安装版 Release 支持启用开机无人值守，要求管理员权限。首次用命令启用前先退出普通客户端，也可直接在运行中的客户端开启「设置 → 开机自启」。使用 ID 连接时需先取得有效设备 ID |
| `--unattended-disable` | 关闭开机无人值守，保留机器身份，要求管理员权限 |
| `--purge-unattended-profile` | 删除 `%ProgramData%\CrossDeskUnattended` 中的机器共享身份和无人值守资料 |
| `--purge-local-data` | 删除上述机器资料，以及执行命令的用户和 SYSTEM 的 Local / Roaming AppData 中的 `CrossDesk` 目录 |

两个清理命令都要求管理员先关闭客户端并卸载服务。**即使从便携版执行 `--purge-local-data`，也会删除同机安装版在上述位置的数据，便携程序旁的 `data` 目录仍会保留。** 删除机器共享身份会影响后续设备 ID 和连接密码。详见 [Windows 无人值守说明](USER_GUIDE.md#开机后尚未登录时远控)。

<a id="windows-driver-deployment"></a>

### Windows 虚拟显示驱动部署

交互安装时，Windows 可能要求确认 VDD 发布者。核对后选择“安装”即可，可以取消勾选“始终信任”。如果已通过 WinGet 或安装包 `/S` 静默安装，可在被控端用管理员终端进入安装目录，运行 `.\CrossDesk.exe --install-display-driver` 补装。

静默安装会复用已有驱动，或让 Windows 在不弹窗的情况下验证并预装驱动包。若 VDD 发布者尚未获信任（`0xE0000242`），安装器会记录警告并继续注册服务。安装账户的 `%LOCALAPPDATA%\CrossDesk\logs\crossdesk-driver-setup.log` 会显示 `vdd_stage_failed:3758096962`。服务注册失败、其他驱动错误及重启状态（`3010`、`3017`）仍会返回非零退出码。

企业部署时，请先按被控端的系统和原生架构核验驱动目录下 `MttVDD.cat` 的数字签名，并通过可信渠道核对签名证书指纹。

| 系统 | 驱动版本 | x64 目录 | ARM64 目录 |
| --- | --- | --- | --- |
| Windows 10 客户端 | 24.12.24 | `vdd\win10\x64` | `vdd\win10\ARM64` |
| Windows 11 | 26.12.3 | `vdd\x64` | `vdd\ARM64` |

如果 Windows 10 已暂存 26.12.3，请在没有活动虚拟屏的维护窗口运行安装命令。CrossDesk 仅迁移可确认归属且未共享的驱动包。日志中的 `vdd_driver_conflict` 表示需要检查设备占用、驱动归属或实际绑定版本。仅暂存 24.12.24 不能保证 Windows 会选用它。

经管理员批准后，可通过组策略将该签名证书部署到本地计算机的[受信任的发布者](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/trusted-publishers-certificate-store)。此授权也适用于同一证书签署的其他驱动包。证书轮换时需重新核验。CrossDesk 不会自动导入证书。

部署脚本可在安装目录中用管理员 PowerShell 单独重试并核对预装结果。驱动命令会返回实际错误码，包括 `0xE0000242`。返回 `0` 表示驱动包已就绪，虚拟屏在使用时创建。

```powershell
$driver = Start-Process .\CrossDesk.exe -ArgumentList '--install-display-driver', '--silent' -Wait -PassThru
'0x{0:X8}' -f $driver.ExitCode
```

### 核对 Windows 服务器与中继配置

先确定这台机器从哪里加载配置，再检查 `[Settings]` 中的键。

| 运行方式 | 配置来源 |
| --- | --- |
| Windows 安装版 Release，未配置机器共享身份 | 当前用户的 `%LOCALAPPDATA%\CrossDesk\cache\config.ini` |
| Windows 安装版 Release，已配置机器共享身份 | `%ProgramData%\CrossDeskUnattended\shared-identity.json` 的 `host_config` 字段保存 INI 内容。后台主机启动时用它生成 `host\config.ini`，桌面客户端接入时会用它覆盖用户缓存中的服务器和中继设置 |
| Windows 便携版 | 可执行文件旁的 `data\config.ini` |

| 键 | 含义 |
| --- | --- |
| `signal_server_host` | 自建信令服务器地址 |
| `signal_server_port` | 自建信令服务器端口，范围为 1–65535 |
| `enable_self_hosted` | 是否启用自建服务器，保存为 `true` / `false` |
| `turn_mode` | `0` 关闭、`1` 自动、`2` 强制 UDP 中继、`3` 强制 TCP 中继、`4` 仅使用服务端提供的中继 |

机器共享资料仅管理员和 SYSTEM 可访问。上述路径和键可用于核查已有设置。批量修改请使用上面的设备管理命令，避免直接编辑正在使用的配置或机器共享资料。
