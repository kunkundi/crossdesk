# 被控端命令行与平台限制

[返回文档导航](README.md)

本文介绍被控电脑上桌面程序的命令。要从终端连接另一台电脑，请使用单独的 [crossdesk-cli 控制端](../apps/cli/README.md)。下列功能以当前源码为准，已发布版本可能不同。

| 被控端 | 可用入口 | 修改连接密码、自建服务器和中继 |
| --- | --- | --- |
| Linux | 无头进程的交互控制台；参见 [Linux 无头运行](HEADLESS.md) | 在运行中的交互控制台操作 |
| Windows | `CrossDesk.exe` 的服务、无人值守和驱动维护参数 | 当前没有对应的被控端命令行参数；使用桌面设置 |
| macOS | 使用桌面界面 | 当前没有对应的被控端命令行参数；使用桌面设置 |

## Linux 无头控制台

通过安装包启动 `crossdesk --headless`，或从源码目录启动 `xmake r crossdesk --headless`。程序启动后，在**同一个终端的交互控制台**输入下列命令；它们不是可以直接附在 `crossdesk` 后面的一次性命令行参数。

| 控制台命令 | 作用 |
| --- | --- |
| `status` | 查看设备 ID、在线状态和连接密码 |
| `settings show` | 查看设置 |
| `settings set server_host <地址>` | 设置自建信令服务器地址 |
| `settings set server_port <端口>` | 设置 1–65535 的端口 |
| `settings set self_hosted on` | 在配置地址和端口后启用自建服务器 |
| `settings set turn <off\|auto\|udp\|tcp>` | 关闭、自动选择或强制 UDP / TCP 中继 |
| `password` | 交互输入并提交新密码 |
| `random` | 生成并提交随机密码 |
| `help` / `quit` | 查看命令或退出程序 |

修改连接相关设置前先结束远程会话；修改自建服务器或中继设置后可能重新连接。修改密码需要连接信令服务器并等待服务器确认。非交互运行时明文密码会被隐藏。完整的参数、设置值和生效条件见 [无头控制台说明](HEADLESS.md#命令行控制台)。

## Windows 服务、无人值守和驱动维护

在完整安装目录中打开管理员 PowerShell。服务管理命令依赖同目录的 `crossdesk_service.exe`；安装及部署要求见[手动部署与服务管理](USER_GUIDE.md#开机后尚未登录时远控)。

```powershell
.\CrossDesk.exe --service-help
.\CrossDesk.exe --service-status
.\CrossDesk.exe --service-ping
.\CrossDesk.exe --unattended-status
```

`--unattended-status` 要求管理员权限；输出可能包含设备 ID、在线状态、宿主模式和连接密码，请按凭据保护终端输出。`--service-status` 和 `--service-ping` 查询服务响应，不等同于无人值守状态。这两个查询的处理代码在输出服务响应后返回 0，因此不能仅凭退出码判断服务是否正常。Windows 图形程序会将输出重新绑定到控制台，不应假设这些命令提供可重定向的机器接口。

| 参数 | 作用 |
| --- | --- |
| `--service-install` / `--service-repair` | 安装服务，或更新服务路径并重启 |
| `--service-start` / `--service-stop` | 启动或停止服务 |
| `--service-uninstall` | 卸载服务；单独卸载会保留机器身份 |
| `--service-sas` | 请求服务发送安全注意序列 |
| `--install-display-driver` / `--install-audio-driver` | 安装虚拟显示驱动或 VB-CABLE 音频驱动；要求管理员权限 |
| `--unattended-enable` / `--unattended-disable` | 启用或关闭开机无人值守；要求管理员权限 |
| `--purge-unattended-profile` | 删除机器无人值守资料 |
| `--purge-local-data` | 删除卸载数据，包括机器身份和本地应用数据 |

删除资料前程序要求关闭客户端并卸载服务；删除机器身份会影响后续设备 ID 和连接密码。启停服务可能中断远程连接。完整的连接方式、权限和数据保留行为见 [Windows 无人值守说明](USER_GUIDE.md#开机后尚未登录时远控)。

Windows 的服务管理参数不提供修改连接密码、自建服务器或中继的操作。安装版当前用户的配置文件为 `%LOCALAPPDATA%\CrossDesk\cache\config.ini`，便携版为可执行文件旁的 `data\config.ini`；这是桌面程序配置，不是下面提到的机器共享身份资料。

源码中 `[Settings]` 下相关键及其含义如下，便于检查已有配置：

| 键 | 含义 |
| --- | --- |
| `signal_server_host` | 自建信令服务器地址 |
| `signal_server_port` | 自建信令服务器端口 |
| `enable_self_hosted` | 是否启用自建服务器，保存为 `true` / `false` |
| `turn_mode` | `0` 关闭、`1` 自动、`2` 强制 UDP 中继、`3` 强制 TCP 中继 |

直接编辑配置文件不等同于受支持的命令行接口：设置校验、正在运行的进程和机器共享身份均可能影响结果。需要批量管理时，请先使用桌面设置并验证连接；不要把这些键当作已支持的远程配置 API。共享身份资料的位置和访问权限见 [Windows 无人值守说明](USER_GUIDE.md#开机后尚未登录时远控)。
