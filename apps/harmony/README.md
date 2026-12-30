# CrossDesk HarmonyOS

[使用指南](../../docs/USER_GUIDE.md#harmonyos) · [构建与安装](#构建) · [PC 平台适配](desktop-port/README.md) · [移动端功能](MOBILE_PARITY.md)

鸿蒙 PC 只保留共享 Slint 桌面客户端；手机和平板使用独立 ArkUI 控制端。旧 ArkUI PC 界面、独立 PC 会话状态机和早期 Slint 验证程序已移除。

| 设备 | 实现 | 要求与说明 |
| --- | --- | --- |
| PC（`2in1`） | 公共桌面 UI、业务逻辑和鸿蒙平台适配 | API 26、arm64；[桌面构建、权限与验收](desktop-port/README.md) |
| 手机 / 平板 | ArkUI 移动控制端 | 兼容 API 20、目标 API 26、arm64；[功能对照与验收](MOBILE_PARITY.md) |

两者仍为开发版。已完成的模拟器验证及未完成的真机验收见各端说明。

手机全屏会话默认开启“自动旋转屏幕”。即使控制中心已锁定屏幕方向，远程画面也会随手机旋转，无需更改系统设置。在会话控制栏关闭此选项可锁定当前朝向，重连时沿用已保存的横屏或竖屏。也可在连接前到“设置 → 会话设置 → 屏幕方向”关闭此选项来锁定竖屏。开启设备专属设置后，选择随被控设备保存，否则使用全局默认值。平板和多窗口始终遵循系统旋转设置。

## 手机和平板的鼠标与键盘

连接 Mac 或 Windows 电脑时，外接键盘可以直接使用远端中文输入法。点按鸿蒙系统键盘时仍在本机选词。若本机正在组词，请先选词或取消。

连接 Mac 时，在 **悬浮菜单 → 按键映射** 中选择 **快捷键习惯**，外接键盘的 Ctrl+C、Ctrl+V 就会发送 Command+C、Command+V。也可以选择 **物理位置** 或单独调整修饰键。默认使用原始按键，屏幕快捷键和游戏模式不受影响。

在 **按键映射** 中点 **添加替代规则**，可替换左右修饰键、Caps Lock、F1–F12、Esc、Tab 和方向键等。例如，选择本地右 Alt 和远端 Win，保存后按右 Alt+R 即可在远端 Windows 打开“运行”。在鸿蒙电脑版上，点击会话控制栏的键盘图标即可打开 **按键映射**。

在相对和绝对鼠标模式下，单指轻点左击，连点两次双击，直接滑动移动光标。拖动文件时，先在目标上长按，等左键按住后再移动，抬手放下。双指轻点一次可右击，也可点虚拟右键。双指滑动滚动远端，三指拖动平移放大的画面。菜单中的「键盘」优先打开系统输入法。工具栏可切换到底部电脑键盘，选择字母数字或符号功能页。

## 移动端游戏模式

连接主机后，在会话悬浮菜单中打开「游戏模式」。首次进入游戏模式时默认使用「空白布局」，画面上没有摇杆和动作键。下次进入时会恢复上次使用的布局。

在悬浮菜单中点「虚拟鼠标」可展开面板。游戏模式只支持跟随操作，拖动面板顶边即可移动指针，滑动空白区域仍可转动视角。编辑游戏按键时，面板会暂时隐藏。游戏模式默认收起面板，单独记住上次的显隐选择。

在悬浮菜单中点「编辑游戏按键」，再点编辑栏里的布局名称，可以切换到「WASD」。这套布局包含支持斜向移动的 WASD 摇杆，以及鼠标左键、右键、空格和 R 四个动作键。

接入支持相对鼠标输入的 Windows、macOS 或 Linux 主机时，滑动空白区域可以持续转向，按住 LMB 或 RMB 拖动可以边开火或瞄准边转向。连接较旧的主机或鸿蒙电脑时也可使用摇杆和动作键，鼠标按钮在客户端当前指针位置点击。

被控端支持触摸输入时，游戏模式下轻点控件外的画面即可选中地图传送点，也可以按住摇杆同时点选。滑动空白区域仍可转向。需要拖动地图或双指缩放时，可同时开启「原生触控」，让游戏直接处理控件外的手势。此时可按住 LMB 或 RMB 拖动转向。

在「编辑游戏按键」中，可以按游戏需要调整布局。

- 点「+」添加方向摇杆、键盘按键或鼠标按键。每套布局最多有一个摇杆，动作键数量没有固定上限。
- 轻点控件选中它，黄色描边和百分比会标出当前控件。单指拖动可调整位置，也可以拖到画面顶部。双指捏合或张开可在 50% 至 300% 之间缩放，抬起一指即保存。
- 再点一次选中的控件，可以改键、指定大小或删除。删除摇杆后，在同一布局重新添加会恢复之前的位置、大小和键位。
- 点击布局名称打开「布局方案」，可以复制、重命名和切换布局。本机最多保存 12 套布局。
- 编辑栏挡住控件时，点「⇅」把编辑栏移到另一侧。点「✓」完成编辑并返回游戏。

## 移动端快捷键

已连接时，系统返回会收起打开的面板或悬浮键盘，远控保持连接。要结束会话，请在悬浮菜单中选择「断开连接」并确认。系统接管实体 Esc 时，可用悬浮键盘发送 Esc。

手机和平板在现有悬浮键盘上提供常用快捷键栏和“更多”入口；更多面板替换按键区域，包含“常用 / 按键 / 系统 / 我的”。预设根据远端 Windows、macOS、Linux 适配，Linux 系统预设需选择 GNOME 或 KDE Plasma。当前输入入口仍是 ArkUI 悬浮键盘，未改为系统输入法。

悬浮电脑键盘可以直接发送 F1–F12。连接 Windows 时，点 Win 可打开或收起远端开始菜单，点 Win+ 后再点另一个键可发送组合键。

管理页独立处理本地输入，支持 16 个自定义组合、每个远端平台 8 个固定项，以及排序、编辑和删除。配置保存在本机，组合键使用同一条原生队列任务发送，按反序释放修饰键，并校验连接代次。

## 移动端可信设备鉴权

手机和平板的“设置 → 本机配对信息”支持查看指纹和复制配对信息。在被控电脑的“管理可信设备 → 添加可信设备”中粘贴并核对指纹后，可以连接开启“仅允许可信设备控制”的电脑；连接密码仍需验证。

移动模式使用共享 Ed25519 挑战响应协议，私钥通过 AssetStore 持久保存并禁止同步，不放入缓存、日志或配对信息。重启、清理缓存、更换服务器和本机登录 ID 不改变公钥；已初始化的密钥损坏、不可用或丢失时报告错误，不自动换钥。清除应用数据或重新安装后需要重新配对。

## 构建

依赖仓库沿用 Windows/macOS/Linux 的 Xmake 策略：使用默认仓库或调用环境指定的 `XMAKE_GLOBALDIR` / `XMAKE_MAIN_REPO`，不固定或校验仓库提交。鸿蒙 PC 与移动端共用此规则，SDK、编译产物和依赖安装缓存仍按平台隔离。

在仓库根目录执行，当前构建脚本面向 macOS：

```bash
# 默认构建 PC：MiniRTC、Slint runtime、公共桌面应用和 HAP
python3 apps/harmony/scripts/build.py

# PC 增量构建：复用已生成的 runtime；补丁变化仍会触发重建
python3 apps/harmony/scripts/build.py --reuse-runtime

# 手机 / 平板：独立控制端，不包含 PC 采集和输入注入代码
python3 apps/harmony/scripts/build.py --mobile

# 仅准备 PC 的 MiniRTC 依赖；不再构建旧 ArkUI PC 核心
python3 apps/harmony/scripts/build.py --native-only

# 使用已有原生依赖重新打包
python3 apps/harmony/scripts/build.py --hap-only --reuse-runtime
python3 apps/harmony/scripts/build.py --mobile --hap-only
```

`--release` 选择 release HAP；原生依赖默认使用 release。PC 的安装、设备选择、版本号、权限和签名选项见 `python3 apps/harmony/scripts/build_desktop.py --help`，也可直接传给默认的 `build.py`。移动端仅构建控制端核心时使用 `--mobile --native-only`。

需要 DevEco Studio（SDK、Native SDK、Node、ohpm、hvigor、Java）、Xmake 3.1.1+ 和完整的 MiniRTC 子模块。PC 另需 Python 3.12+、Rust 1.95+ 和主机版 Slint compiler 1.19.1；移动端需 Python 3.10+。如果系统 Python 版本过旧，可使用 `/opt/homebrew/bin/python3`。

| 环境变量 | 用途 / 默认值 |
| --- | --- |
| `DEVECO_STUDIO_HOME` | `/Applications/DevEco-Studio.app/Contents` |
| `DEVECO_SDK_HOME` | `$DEVECO_STUDIO_HOME/sdk`，包含 `default/openharmony/native` |
| `XMAKE_BIN` | PATH 中的 `xmake`；本机也可指定 `$HOME/.local/bin/xmake` |
| `SLINT_COMPILER` | 主机 Slint compiler；默认查找 Xmake 的 1.19.1 缓存 |

脚本使用独立的 Xmake 配置与包缓存，不切换仓库根目录的桌面配置。Slint、libcurl 和 Python 构建工具版本由构建配置指定；Xmake 包仓库沿用上文的选择策略。PC 与移动端构建共用锁，避免同时改写原生依赖。

## GitHub Actions 构建

`Build HarmonyOS` 工作流在 GitHub 的 Ubuntu 24.04 x64 runner 上交叉编译 ARM64 PC 和手机/平板，
也由主 `Build and Release` 工作流调用。可在 Actions 中单独手动运行；涉及鸿蒙及共享代码的 PR 也会触发。
两项构建均调用现有 `build.py --release`，检查实际 HAP 内的 ArkTS、ARM64 动态库、依赖、权限和设备类型，
再运行对应的主机侧回归测试。未使用签名证书，不需要本机安装 DevEco 或持有 Mac。

CI 使用 **Command Line Tools 26.0.0.821 / API 26**，从 `ErBWs/ohos-sdk` 的固定 GitHub Release 镜像下载。
该镜像将 Linux 工具包转为 tar.gz 后分卷；工作流固定合并后 tar.gz 的 SHA-256 并在解压前校验。
这是社区镜像，不是华为官方托管的 CI 服务。工具链升级时须一并核对版本、API 和固定校验和，不能只改版本号。
CLI 中的 SDK、Node、ohpm、hvigor 通过临时目录链接映射为原脚本使用的 DevEco 布局；Java 使用 Temurin 21。
Slint 主机编译器使用官方 1.19.1 Linux x64 预编译包并校验 SHA-256；鸿蒙 runtime 仍按原脚本从源码交叉编译。
主机侧回归测试通过 `CXX=clang++` 使用 Linux Clang 解析 SDK 头文件；原测试默认的 `c++` 选择保留。
这只适配 CI 构建环境，原本面向 macOS 的本机默认路径和客户端行为不变。
鸿蒙任务独立运行，不作为原有平台发布的前置条件；构建失败会明确显示，不以跳过任务冒充成功。

成功后下载 `crossdesk-harmony-desktop-arm64-unsigned` 和
`crossdesk-harmony-mobile-arm64-unsigned` 两份 Actions artifact。它们是**未签名 HAP**，
不是可直接安装的正式发行包；设备安装仍需要按下文使用自己的 DevEco 签名配置。
GitHub 编译和打包通过也不代表真机录屏、输入或中继会话已经验收。

## 工程与产物

| 客户端 | 华为开发者中心应用包名 | 生成的 DevEco 工程 |
| --- | --- | --- |
| PC | `com.chunkdash.crossdesk` | `apps/harmony/.native/slint-poc/desktop-project` |
| 手机 / 平板 | `com.chunkdash.crossdesk.mobile` | `apps/harmony/.native/mobile-project` |

HAP 均位于对应工程的 `entry/build/default/outputs/default/entry-default-unsigned.hap`。PC 的 `slint-poc` 缓存名保留以复用现有 Rust 构建缓存，源码中已没有验证程序。

`AppScope/app.json5` 使用移动端包名。PC 构建脚本生成桌面工程时写入独立的 PC 包名，两端共用版本号、图标和 **CrossDesk** 名称资源。签名时分别选择对应应用的 Profile。使用旧包名的移动端和旧 PC 验证包 `cn.crossdesk.slintdesktop` 的本地数据不会自动迁移到新包名。

使用 DevEco 打开生成工程进行调试和签名。请修改本目录源码后重新执行脚本；生成工程不是源码入口。移动端构建会重新生成源码与库目录；PC 首次从旧构建迁移时会清除旧桥接目标的产物。两端打包后均检查实际 HAP 的设备类型、权限、ArkTS、ARM64 库、SONAME 和依赖，拒绝混入已移除入口的库。

签名材料与本机配置放在仓库外或已忽略的 `.native` 中；PC 使用显式 `--signing-config`，不会继承移动工程的签名。MiniRTC 是独立 Git 子模块，交付时需要保留其中的鸿蒙适配改动。

### PC 剪贴板权限

PC 发布包（`--release`，含 GitHub Actions 产物）默认声明 `ohos.permission.READ_PASTEBOARD`，不申请全局键盘钩子。自动发送本机文本需要为 PC 应用 `com.chunkdash.crossdesk` 配置对应的签名 Profile 并取得系统授权。调试构建可加 `--clipboard-permission` 单独启用。没有该 ACL 的 Profile 可使用 `--no-clipboard-permission` 重新构建，详见 [PC 权限说明](desktop-port/README.md#全局输入和后台剪贴板权限)。

### 移动端剪贴板权限

手机和平板默认双向同步文本。自动发送本机文本需要 `ohos.permission.READ_PASTEBOARD`，该权限属于[受限开放权限](https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/restricted-permissions/)。签名前请为移动端应用[申请 ACL 权限](https://developer.huawei.com/consumer/cn/doc/app/agc-help-apply-acl-0000002394212138/)，获批后使用包含该权限的 Profile。生成未签名 HAP 不代表应用已获得权限。

在前台控制会话中，CrossDesk 检测到新复制的文本后才按需[请求系统读取授权](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/get-pastedata-permission-guidelines/)。用户拒绝后，仍可用系统粘贴按钮手动发送。关闭「双向自动同步文本剪贴板」可同时停用本机自动发送和远端自动写入。

## 代码与验证

- `desktop-port/`：PC 平台服务、窗口、输入法、Slint 适配及 runtime 补丁；业务逻辑和 UI 直接编译 `apps/desktop`。
- `entry/src/main/`：移动 ArkUI 页面与移动 N-API 桥接。
- `native/mobile_session.*`、`media.*`：移动控制会话、OHCodec Surface 直出及 NV12 GLES 显示回退。
- `native/audio.*`：两端共用的 OHAudio 播放服务。
- `native/capture*`、`input.*`：PC 录屏与被控输入；`key_mapping.h` 也由移动端使用。
- `libs/wire`：仓库公共协议。
- `libs/controller/include/file_transfer_core.h`：鸿蒙 PC、其他桌面平台和移动端共用的文件传输核心；`mobile_file_transfer_session.h` 仅保留移动端文件生命周期适配。

文件传输使用同一份分块、确认窗口、乱序重组、超时和取消逻辑，保持现有 wire 格式。PC 继续使用公共桌面的多文件队列、进度列表、目录设置及同名文件追加时间戳规则，不删除发送原文件。桌面接收状态按连接和对端隔离，反馈只接受对应对端的 ACK，断开时清理未完成的接收文件。

手机和平板在远控菜单打开「文件传输」，选择「远端文件」浏览电脑主目录和磁盘，勾选同一目录中的文件后点「下载」。每次最多选择 256 个文件。选择「发送文件」可多选本机文件，发送中也可继续添加。传输列表显示逐项进度和失败数量，发送失败项可单独重试。队列逐个读取文件，每次发送完成或失败后清理临时副本。收件保存在独立子目录，可逐项保存到系统文件夹。导出同名文件时会建议不同的文件名。

```bash
python3 apps/harmony/tests/run.py --desktop --mobile
python3 apps/harmony/tests/verify_hap.py
python3 apps/harmony/tests/verify_hap.py --mobile \
  apps/harmony/.native/mobile-project/entry/build/default/outputs/default/entry-default-unsigned.hap
```

主机侧测试覆盖协议、输入、采集、显示器、键盘钩子、窗口、输入法、自启动状态及移动生命周期。它们使用 SDK 声明与模拟系统接口；真机录屏、输入授权、多屏、音频、后台与长期会话仍需设备验收。
