# CrossDesk UU Style Client (Windows)

一个基于 CrossDesk 官方 Windows 引擎（v1.7.13 CLI）封装的轻量 WinForms 外壳，界面按 UU 远程的布局和设置中心风格重新设计。只包含外壳源码，不包含任何服务器地址、个人数据、证书或引擎二进制。

A Windows WinForms shell for the CrossDesk engine, styled after a modern remote-desktop client. This directory contains source code only: no server addresses, credentials, certificates, engine binaries, or user data.

## 功能

- 全高左侧栏：本机可被协助卡片、我的设备、全部设备、远程协助、设置。
- 我的设备：设备详情、右键菜单（重命名 / 收藏 / 复制 ID / 删除）、对方最近一次远程桌面缩略图预览；使用设备 ID + 验证码成功连接后自动保存验证码，之后点“进入远程桌面 →”可直接连接。
- 同账号免口令远控：登录同一账户的客户端每 10 秒同步账户下的全部设备（在线/离线）到“我的设备”和“全部设备”，重命名会跨端同步；同账号在线设备可免验证码直连。远程会话窗口标题会自动同步“我的设备”里的命名（例如“客厅电脑”），连接期间重命名也会实时刷新。
- 全部设备：快捷启动卡片网格，背景使用对应设备的真实远程桌面缩略图，支持右键菜单、删除、一键直连。
- 连接页：设备 ID / 6 位验证码输入、剪贴板识别、最近连接、本机协助卡。
- 本机协助：本机 ID/验证码显示、刷新、手动修改、复制分享、允许协助开关。
- 设置中心 5 个 Tab：
  - **常规**：启动自动协助、开机自启、防止休眠、自动更新、关闭窗口行为、拖拽文件浮窗、剪贴板识别、文件保存路径、主题。
  - **安全**：被控隐私屏保、黑屏、本地解锁、断线锁屏、仅受信任设备、SRTP、被控静音，重启引擎生效。
  - **键盘**：18 项功能快捷键（查看 / 捕获修改 / 冲突检测 / 清除 / 还原默认）与 macOS 按键映射；全局快捷键使用 `WH_KEYBOARD_LL` 低级键盘钩子，仅在客户端前台或 CrossDesk 远程会话窗口存在时生效，避免抢占其他软件热键。
  - **网络**：TURN 中继、IP 直连、实时码率、代理设置、文件路径、远程开机协助（枚举网卡 MAC/IP）。
  - **公网服务端**：信令服务器、更新清单 latest.json、TURN 模式、自定义根证书、保存并重启引擎、恢复默认、TCP 连通性测试、⚠ 填写说明弹窗。
- 白天 / 黑夜双皮肤，应用内 Toast 提示，托盘单图标，无官方默认界面闪现。

## 界面预览

截图使用演示设备（`910 000 0xx`）和占位服务器信息，不包含任何真实设备、账号或公网地址。

| 深色主界面 | 浅色主界面 | 全部设备 |
| --- | --- | --- |
| ![深色主界面](docs/screenshots/01-main-dark.png) | ![浅色主界面](docs/screenshots/02-main-light.png) | ![全部设备](docs/screenshots/03-all-devices.png) |

| 本机协助 | 功能快捷键 | 公网服务端配置 |
| --- | --- | --- |
| ![本机协助](docs/screenshots/04-local-assist.png) | ![功能快捷键](docs/screenshots/05-shortcuts.png) | ![公网服务端配置](docs/screenshots/06-server-settings.png) |

## 目录

```
Program.cs          入口、单实例、--apply-update 自更新 helper
Engine.cs           引擎宿主、AppSettings、payload 解压与 ACL 修复、证书信任、CLI 调用、config.ini 同步
EngineUi.cs         UIAutomation 自动填写官方连接界面
MainForm.cs         设备模型、最近连接/收藏/验证码记忆、缩略图缓存、设置动作、公网校验、快捷键与键盘钩子、更新流程
MainForm.Paint.cs   全部自绘界面（侧栏、详情、快捷启动卡片、设置 5 Tab、各弹窗、预览背景）
SwitchBackPill.cs   旧版悬浮胶囊（保留兼容，默认不创建）
app.manifest        应用清单（DPI aware / asInvoker）
app.ico             应用图标
build.ps1           一键编译脚本（无需 Visual Studio）
make_icon.py        图标生成脚本（可选，需要 Pillow）
```

## 构建

环境要求：

- Windows 10/11 x64
- .NET Framework 4.x（使用系统自带的 `csc.exe`，C# 5 语法）
- CrossDesk 官方 Windows 引擎包（本项目针对 v1.7.13 的 CLI 与窗口接口；其他版本可能需要调整 `Engine.cs` 的 `ReleaseTag` 和 CLI 参数）

构建前需要准备（均不提交到 Git，已写入 `.gitignore`）：

1. `payload.zip`（必需）：CrossDesk 官方 Windows 引擎的文件压缩包，压缩包根目录为 `CrossDesk.exe` 以及配套的 `crossdesk_service.exe`、`crossdesk_session_helper.exe` 等文件；可按官方便携版/安装版安装目录打包。运行时会解压到 `%LOCALAPPDATA%\CrossDeskUU\app`。
2. `root.cer`（可选）：自建 HTTPS 服务器使用自签名 CA 时放置，编译时嵌入为资源并在运行时导入受信任根存储；如果不使用自建 CA，可以不提供，程序会直接使用系统信任链，也可以在设置 → 公网服务端中另选证书文件。

把文件放到本目录后执行：

```powershell
.\build.ps1
```

或指定路径：

```powershell
.\build.ps1 -PayloadPath D:\crossdesk-engine\payload.zip -RootCertPath D:\certs\root.cer
```

产物输出到 `dist\CrossDeskUU.exe`。也可以手动执行 `csc.exe` 编译，核心参数：`/target:winexe /platform:x64 /optimize+`，引用 `System.dll`、`System.Core.dll`、`System.Windows.Forms.dll`、`System.Drawing.dll`、`System.IO.Compression.dll`、`System.IO.Compression.FileSystem.dll` 以及 WPF 的 `UIAutomationClient.dll`、`UIAutomationTypes.dll`、`WindowsBase.dll`，资源包含 `payload.zip` 与可选的 `root.cer`。

## 运行与配置

- 首次运行会解压引擎到 `%LOCALAPPDATA%\CrossDeskUU\app`。
- 配置文件：`%LOCALAPPDATA%\CrossDeskUU\settings.ini`（UTF-8，无 BOM）；引擎配置在 `%LOCALAPPDATA%\CrossDeskUU\app\data\config.ini`。
- 默认信令服务器为 `public`（CrossDesk 官方公共节点）；默认更新清单为占位地址，请在 设置 → 公网服务端 填写自己的 `host:port` 与 `latest.json` 地址后点“保存并应用”。
- 同账号免口令远控需要自建账户服务：客户端按当前信令服务器主机连接 `https://<host>:28043/account/`（提供注册、登录、设备上报/列表/重命名/验证码查询等接口）。账户服务、更新分发服务及其部署配置不在本目录中。
- 若使用自建服务器：信令地址填 `host:port`（不要带 `http://`），更新地址填完整的 `http(s)://.../latest.json`；自签名证书可放在 `root.cer` 或通过“选择证书…”指定。
- 修改安全、网络或公网服务端配置后需要重启远程引擎；在公网页点“保存并应用”会自动重启。

## 隐私说明

本目录是清理后的公开发布版本：

- 不包含任何个人公网 IP、私有域名、SSH 信息、设备 ID、设备名、账号密码或本地路径；
- 不包含自签名根证书、私钥、引擎二进制（`payload.zip`）、私有账户服务或更新分发服务；
- 示例服务器统一使用 `your-server.example.com` / `example.com`，默认连接 CrossDesk 官方公共服务器 `public`。

## 许可证

与上级仓库一致，遵循 GPL-3.0（见仓库根目录 `LICENSE`）。