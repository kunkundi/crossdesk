# 版本与发布管理

[返回首页](README_ZH.md) · [自行构建](BUILD.md)

## 查看已安装版本

桌面端打开 **菜单 → 关于**，移动端打开 **设置 → 关于**。反馈问题时同时提供控制端和被控端的版本；使用 CLI 或 MCP 时，还应提供工具包版本。

下载页面的版本、应用显示的版本和仓库当前源码不一定相同。需要复现某个安装包时，优先使用关于页或开源信息中记录的源码标签、提交，而不是直接下载最新分支。

仅构建日期变化不会触发桌面升级提示，更新比较使用数字版本和补丁号。更新方式见 [更新指南](UPDATER.md)。

## 源码版本管理

在仓库根目录使用 `python3 scripts/version.py` 查看、修改和检查版本，需要 Python 3.9 或更新版本，无需安装第三方依赖。桌面、Android、iOS 和 HarmonyOS 共用客户端版本。设置或递增客户端发布版本时，脚本会同步更新 MCP、CLI、DSH 插件和 MCP 的原生依赖。Pi 扩展独立编号。脚本只修改源码配置，不会创建 Git 标签、提交代码、构建或发布安装包。

准备客户端发布时，只需设置一次版本，再按要推送的标签检查。以下以 `v1.7.12` 为例。

```sh
python3 scripts/version.py set client 1.7.12
python3 scripts/version.py check --release v1.7.12
```

| 发布标签示例 | 设置命令 | 客户端源码版本 | MCP、CLI、DSH 版本 |
| --- | --- | --- | --- |
| `v1.7.12` 或 `v1.7.12-20261215` | `set client 1.7.12` | `1.7.12` | `1.7.12` |
| `v1.7.12-1` 或 `v1.7.12-1-20261215` | `set client 1.7.12-1` | `1.7.12` | `1.7.12-1` |

推送主版本标签 `v*` 后，客户端发布成功就会自动发布同版本的 CLI 和 MCP。构建日期不写入 npm 版本。只增加热修订号时，客户端基础版本和移动端构建号保持不变。带 `-1` 等后缀的版本发布到 `next`，无后缀的版本发布到 `latest`。

## 查看和检查

```sh
python3 scripts/version.py show
python3 scripts/version.py show client
python3 scripts/version.py show mcp
python3 scripts/version.py show --json
python3 scripts/version.py show desktop --field version
python3 scripts/version.py check
```

`check` 校验版本格式、移动端构建号、重复字段和分组版本一致性。发现不一致时返回非零退出码并指出组件；用 `set client <版本>` 统一客户端和工具版本，用 `set cli <版本>` 或 `set mcp <版本>` 统一 CLI、MCP、DSH 及原生依赖。单独检查任一客户端都会检查全部客户端；`check cli` 和 `check mcp` 也都会检查整个工具分组。

`Check component versions` GitHub Action 在 push、PR 和手动运行时执行全部检查。推送 `v*`、`android-v*` 或 `ios-v*` 发布标签时，各构建工作流的 `check` 还会根据标签校验客户端和工具版本，不一致时停止。单独发布 Android 或 iOS 不触发 npm 发布。

## 可管理的组件

| 组件参数 | 版本来源及同步范围 |
| --- | --- |
| `client` | 统一管理客户端和工具发布版本，分别保留 Android、iOS、HarmonyOS 的构建号。`mobile` 是同一分组的别名 |
| `desktop` | 修改版本时同步全部客户端和工具版本。版本写入 `apps/desktop/xmake/options.lua` 的 `CROSSDESK_VERSION` 默认值，供 Windows、macOS、Linux 共用 |
| `android` | 修改版本时同步全部客户端和工具版本。`--build` 和 `bump android build` 只指定 Gradle 的 `crossdeskVersionCode` |
| `ios` | 修改版本时同步全部客户端和工具版本。`--build` 和 `bump ios build` 只指定 `CURRENT_PROJECT_VERSION`，同步 Debug 和 Release |
| `harmony` | 修改版本时同步全部客户端和工具版本。`--build` 和 `bump harmony build` 只指定 `AppScope/app.json5` 的 `versionCode` |
| `cli` | 同步 CLI、MCP、DSH 和 MCP 的 CLI 依赖；CLI 写入 `apps/cli/package.json` 与 `apps/cli/xmake.lua`，五个平台原生 npm 包及入口包在打包时继承此版本 |
| `mcp` | 与 `cli` 修改范围相同；MCP 写入 `apps/mcp/package.json`、锁文件中的根版本与根包版本、DSH 集成目录的包版本，以及 `src/native.ts` 的 `NATIVE_VERSION` |
| `pi` | `apps/cli/plugins/pi/package.json` 的扩展版本 |

npm 组件若有 `package-lock.json`，脚本会同步其中的根版本和 `packages[""].version`，不会改动依赖包版本。DSH 与 MCP 一起分发，不需要独立设置 DSH 发布版本。HarmonyOS 的模块描述、SDK `modelVersion` 和本地类型库版本不属于应用发布版本，保持各自的用途。

## 设置版本

以下均为命令示例，替换为准备发布的版本：

```sh
python3 scripts/version.py set client 1.7.12 --android-build 11 --ios-build 12 --harmony-build 10007
python3 scripts/version.py set mcp 1.8.0-rc.1
python3 scripts/version.py set pi 0.1.1
```

所有修改命令都支持 `--dry-run`，先显示将要修改的文件差异：

```sh
python3 scripts/version.py set client 1.7.12 --dry-run
```

`set` 的版本参数填写 `X.Y.Z`，客户端热修订使用 `X.Y.Z-N`，省略前缀 `v` 和构建日期。CLI、MCP、Pi 另支持 `X.Y.Z-rc.N` 等预发布版本。客户端基础版本各段限制在 `0–65535`，以适配 Windows 版本资源。

`set client` 可分别传入 `--android-build`、`--ios-build`、`--harmony-build`，不接受含义不明确的 `--build`。`set android 1.7.7 --build 5` 同样会将全部客户端发布版本设为 `1.7.7`，但 `--build 5` 只指定 Android 构建号，其余移动端按各自的构建号递增。`set ios`、`set harmony` 对称处理；`set desktop` 同样同步全部客户端，但不接受 `--build`。

移动端基础版本变化且未显式指定构建号时，该端构建号自动加一。基础版本不变时，脚本保留原构建号，仍会同步工具版本。例如从所有客户端 `1.7.6`、Android / iOS / HarmonyOS 构建号分别为 `4` / `6` / `10001` 执行 `set client 1.7.7`，结果为所有客户端 `1.7.7`、构建号 `5` / `7` / `10002`。修复版本差异时，仅版本实际变化的端自动增加构建号。显式构建号不得降低，修改应用版本时构建号必须增加。脚本统一使用正整数构建号：Android 最大 `2100000000`，iOS 最大 `9999`，HarmonyOS 最大 `2147483647`。

修改前会先验证全部目标字段，验证失败不写文件；写入保留文件格式和权限，并使用逐文件原子替换。发生写入错误时会尝试还原已经写入的文件，修改后仍应检查 `git diff`。

## 递增版本

```sh
python3 scripts/version.py bump cli patch
python3 scripts/version.py bump mcp minor
python3 scripts/version.py bump client patch
python3 scripts/version.py bump client major --dry-run
python3 scripts/version.py bump android build
```

`major`、`minor`、`patch` 递增对应数字，并清零较低位。例如 `1.2.3` 递增 `minor` 得到 `1.3.0`。对 `client`、`mobile` 或任一客户端执行版本递增，都会同步提升全部客户端和工具版本，并分别增加移动端构建号。`bump cli` 和 `bump mcp` 只同步 CLI、MCP、DSH 和 MCP 的原生依赖。分组内原本不一致时，先使用 `set` 明确统一到哪个版本。

`bump android build`、`bump ios build`、`bump harmony build` 只增加指定端的构建号，其余端保持不变；不提供 `bump client build` 或 `bump mobile build`。当前是预发布版本时使用 `set` 明确指定下一个版本，例如 `set mcp 1.8.0-rc.2` 或 `set mcp 1.8.0`。

## CLI、MCP 与 DSH 的共同版本

CLI、MCP、DSH 集成元数据和 MCP 的原生依赖版本必须完全相同，包括预发布后缀。可用 `python3 scripts/version.py show mcp` 查看当前源码版本。单独准备工具预发布版时可以使用 `set mcp` 或 `set cli`，下次设置客户端发布版本时会重新同步。

MCP 通用 npm 包从 `NATIVE_VERSION` 生成五个平台包的精确依赖。MCP 的 `--version`、服务端协议握手和 MCP Apps 面板均使用包版本。DSH 随 MCP 同包分发，不另发插件版本。

主版本发布成功后，[`Build and Release`](../.github/workflows/build.yml) 在同一提交上一次性创建 `cli-v<版本>` 和 `mcp-v<版本>` 标签。任一标签已指向其他提交时停止，保留原标签。工作流先发布并验证五个平台原生包和 CLI 入口，再在五个平台安装并自检 MCP，全部通过后发布 MCP 通用包。

主工作流的 `Publish CLI and MCP to npm` 步骤摘要中有两次发布的链接。主工作流按运行编号跟踪进度。正式发布通过 npm 校验后，子工作流才会上传 `release-result-<运行次数>`。主工作流核对运行编号、运行次数、提交和标签，再向 npm 核对每个包的版本、SHA-512 和 dist-tag。预演不会生成发布结果。

若 npm 发布失败，修复原因后在主工作流选择 **Re-run failed jobs**。主工作流通过 `release-plan-publish` 和 `release-plan-preview` 区分同一标签和提交的正式发布与预演，复用已有正式发布，只重试失败的任务。若结果缺失或校验失败，先检查对应子工作流的产物和 npm 上的包，避免重新构建已发布的版本。

CLI 构建工作流为每个平台附带生成 `crossdesk-mcp-<平台>` 安装包。源码版本不一致时，构建、MCP 打包和发布检查会报错；平台安装包还要求传入的原生包版本一致。工具版本不影响客户端版本和 Pi 扩展版本。

## 与构建和发布配合

每次发布桌面版本或补丁时，在 `apps/desktop/resources/release-notes.json` 中填写该版本面向用户的变更，每条一项。全新安装或升级后首次打开客户端时，同一个「更新内容」弹窗会展示当前版本的变更和赞助信息。同一版本只展示一次。更新内容随安装包提供，按界面语言展示，缺少译文时使用英文。发布流程也从同一文件生成 GitHub Release 和更新清单中的中英文摘要。

客户端版本同时控制本地 Xmake 默认值，以及 GitHub Actions 分支构建未填写 `desktop_version` 时的默认版本。已有 Xmake 配置可能保留缓存，应重新配置；显式 `--CROSSDESK_VERSION`、Actions 的 `desktop_version` 和发布标签继续按原流程覆盖默认值。正式发布时应使标签的基础版本与客户端源码版本一致。日期和热修订后缀仍由发布流程处理，本脚本不修改既有标签格式。各端可分开构建和发布，但共用同一个源码发布版本。

修改并检查后，审阅、提交和推送源码。发布 CrossDesk 时只需推送主版本标签，例如 `v1.7.12` 或 `v1.7.12-1`。若单独发布工具版本，仍可从同一提交先推送 `cli-v<版本>`，等 CLI 发布成功后再推送 `mcp-v<版本>`。移动端沿用 `android-v<版本>-YYYYMMDD`、`ios-v<版本>-YYYYMMDD`。已发布版本不能用不同内容覆盖。

相关说明：[桌面构建](BUILD.md) · [CLI 发布](../apps/cli/docs/npm-distribution.md#ci-与发布) · [MCP 发布](../apps/mcp/DEVELOPMENT.md#github-actions-发布到-npm)。
