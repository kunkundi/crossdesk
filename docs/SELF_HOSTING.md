# 自托管服务器

[返回 README](../README_ZH.md) · [English](SELF_HOSTING_EN.md)

CrossDesk 的信令服务与 TURN 中继由独立的 [CrossDesk Server](https://github.com/kunkundi/crossdesk-server) 项目维护。本页说明部署入口与当前客户端的配置方法；服务端文件请使用同一 Release 中的配套版本。

使用公共服务时无需自行部署。需要让设备接入自己的服务器时，再按本页操作。升级到要求设备身份认证的新版客户端前，请先更新服务端，再让两端使用同一服务器地址和端口。

## 1. 部署服务端

以下步骤面向已安装 Docker Engine 和 Compose 插件的 Linux 服务器；先确认 `docker compose version` 可用。当前 Compose 使用主机网络，分别运行信令服务和 Coturn。

按 [服务端部署文档](https://github.com/kunkundi/crossdesk-server#运行服务)，从其 [Releases](https://github.com/kunkundi/crossdesk-server/releases) 下载 `compose.yaml` 和 `env.example`，放到同一目录。在该目录执行：

```bash
cp env.example .env
```

用文本编辑器修改 `.env`，至少核对以下内容，填写完成后再启动。完整参数以配套的环境文件为准，也可参考服务端仓库的 [环境变量示例](https://github.com/kunkundi/crossdesk-server/blob/admin-dashboard/.env.example)。

| 配置 | 填写内容 |
| --- | --- |
| `CROSSDESK_IMAGE` | 与下载的配置匹配的固定发布 tag |
| `EXTERNAL_IP` / `INTERNAL_IP` | 服务器真实公网 / 内网 IP；不要直接使用示例地址 |
| `CROSSDESK_SERVER_PORT` | 信令端口，例如 `9099` |
| `COTURN_PORT` | 中继端口，例如 `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN 媒体端口范围 |
| `COTURN_AUTH_SECRET` | 信令服务与 Coturn 的共享密钥；不填入客户端 |
| `COTURN_STATELESS_NONCE_SECRET` | 独立生成、持久保存的 nonce 密钥 |
| `CROSSDESK_DATA_DIR` / `CROSSDESK_LOG_DIR` | 数据、证书和日志的持久化位置 |

两个密钥分别用 `openssl rand -hex 32` 生成。防火墙及云安全组需允许信令端口 TCP、中继端口 TCP/UDP，以及所选媒体端口范围 UDP。容器挂载和网络配置见 [官方 Compose 文件](https://github.com/kunkundi/crossdesk-server/blob/admin-dashboard/compose.yaml)。

保存配置后，校验并启动：

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d
sudo docker compose ps
```

## 2. 配置桌面客户端

使用自签证书时，先按 [证书信任步骤](#3-配置信任证书) 在两端导入根证书，再检查连接状态。

1. 断开现有会话，点击主窗口右上角 **☰ → 设置**。
2. 在设置列表中向下滚动，点击 **自托管配置** 一行的 **编辑** 按钮。
3. 填写 **服务器地址**、**信令服务端口**，点击“确认”。地址支持主机名或 IP（如 `my-server.example.com`），也支持带路径的信令地址（如 `my-server.example.com/signal-path`）或 `https://` / `wss://` URL。URL 内明确填写的端口优先；否则使用单独填写的信令服务端口。所有连接均使用 WSS，带路径的地址需要反向代理将该路径转发到信令 WebSocket 服务，普通网页地址不能直接用于信令连接。
4. 回到设置窗口，打开 **自托管配置** 右侧开关，再点击“保存”。
5. 在控制端和被控端执行相同配置。等待两端都显示“已连接服务器”，再使用被控端当前显示的 ID 发起连接。

地址与端口在最后确认设置时一起保存；格式无效或保存失败时会保留输入并显示错误。

<p align="center">
  <img src="images/desktop-self-hosted-zh.png" width="720" alt="当前 Slint 客户端自托管设置：服务器地址与信令端口" />
</p>

切换服务器后请重新核对本机 ID；设备身份与服务端相关，旧服务上的 ID 不应直接套用。

桌面端按信令服务器地址、有效端口及 WebSocket 路径保存自托管身份，切回原服务器时复用对应身份。主机名大小写、末尾的点、等价 IPv6 写法及 URL 中明确填写的端口按现有地址解析规则处理；不同路径仍视为不同服务。公共服务器身份单独保留。

旧版身份缓存没有记录签发服务器。升级后会保留这份未绑定身份；当前服务器没有已保存身份时，客户端等待本机用户或管理员点击状态栏的“确认旧设备身份”。确认框会显示服务器端点和旧 ID：确认归属后可选择“使用旧 ID 登录”，仅在认证成功后绑定；也可明确选择“注册新 ID（保留旧备份）”。取消或尚未选择时继续等待，不自动注册。无人值守设备升级后可能暂时离线，请提前安排本机确认。选择新 ID 后，其他设备需更新连接使用的 ID 和密码。旧身份能否继续使用取决于原服务器记录和正常认证，保留备份不保证认证成功。

身份表无法读取或损坏时停止连接并保留文件，不会通过删除身份来处理密码错误、TLS 错误或断网。

## 3. 配置信任证书

客户端通过 TLS 连接信令服务。证书必须覆盖填写的域名 / IP，且被客户端系统信任。使用受信任 CA 签发的证书时按服务端说明配置证书链；使用自签证书时，需要信任自己部署的根证书。

默认的证书生成脚本只将 `EXTERNAL_IP` 写入证书的地址范围，客户端应填写该 IP。改用域名需要配置包含该域名的证书。升级镜像或修改 `.env` 中的 IP 后，启动脚本仍会复用已有证书。如果 iOS 拒绝旧版脚本签发的 3650 天服务器证书，请按服务端指南换证并在设备上信任新根证书。[服务端换证步骤](https://github.com/kunkundi/crossdesk-server/blob/HEAD/docs/DEPLOYMENT.md#certificate-rotation)

默认证书文件位于服务端数据目录下的 `certs/`。将自己服务器的 `api.crossdesk.cn_root.crt` 下载到客户端机器，再执行对应平台命令；不要导入来源不明的根证书。

**Windows（管理员 PowerShell）：**

```powershell
certutil -addstore "Root" "C:\path\to\api.crossdesk.cn_root.crt"
```

**Ubuntu / Debian：**

```bash
sudo cp /path/to/api.crossdesk.cn_root.crt /usr/local/share/ca-certificates/
sudo update-ca-certificates
```

**macOS：**

```bash
sudo security add-trusted-cert -d -r trustRoot \
  -k /Library/Keychains/System.keychain /path/to/api.crossdesk.cn_root.crt
```

完成后重新打开客户端。自签证书并不等于没有加密，但根证书信任和主机名校验必须正确配置。

## 4. Web 与 iOS

- **Web：** 按 [Web 客户端项目](https://github.com/kunkundi/crossdesk-web-client) 配置自己的信令连接。浏览器必须信任该服务的证书；不要通过关闭 TLS 校验解决证书错误。
- **iOS：** 在“设置 → 服务器”填写信令服务器、信令端口与 STUN/TURN 端口，然后点击“应用”。手动安装根证书描述文件后，在系统的“设置 → 通用 → 关于本机 → 证书信任设置”中为该根证书启用完全信任。

## 排查顺序

- **未连接服务器 / TLS 错误：** 先检查地址、信令端口、证书有效期、证书主机名及根证书信任。
- **已连服务器但设备离线：** 确认两端连接同一服务、被控端仍在运行，并重新复制当前 ID。
- **P2P 连接失败：** 默认已允许中继回退；可开启“强制中继连接”排查直连问题。检查 Coturn 状态、TURN 端口和媒体端口范围，并核对客户端与服务端版本兼容性。
- **配置修改未生效：** 在配置目录重新执行 `sudo docker compose up -d`；单纯重启容器不会应用修改过的环境变量。

日志、备份和迁移操作请参考 [服务端维护说明](https://github.com/kunkundi/crossdesk-server)。

### 强制中继与服务端协议

关闭“强制中继”时保留直连候选，中继作为备用；开启时只使用中继，但协议仍以信令服务端下发为准：仅 UDP 就只用 UDP，仅 TCP 就只用 TCP，两者都有则按 ICE 优先级优选可用 UDP、失败使用 TCP。开关不会另外限定一份协议列表。一端自动、另一端强制中继时，可以通过可达的直连候选→中继候选或中继→中继候选对连接；完整的直连→直连路径需要两端都允许直连。

已有桌面配置 `turn_mode=2`（仅 UDP）和 `turn_mode=3`（仅 TCP）保留原协议。需要改成跟随服务端时，关闭再开启“强制中继”，或在无头控制台选择 `settings set turn relay`。控制台的 `settings set turn udp` 和 `settings set turn tcp` 仍可固定协议。启用远控数据 HTTP 代理时需要 TURN/TCP。

TURN/UDP 遵循系统路由的修复不会代为配置代理 DNS。若 TUIC 代理要求将 UDP 目标域名解析成实际 IP，还需有效的 DNS/本地 hosts 回答及对应服务端 UDP 路由，只有 fake-IP 映射并不满足该条件。

平台入口与共享实现见 [跨平台中继策略](RELAY_POLICY.md)：macOS/鸿蒙 PC 复用桌面开关，移动端可在设置中开启，CLI 使用 `--force-relay`；Web 浏览器使用独立 WebRTC 实现。

## 离线迁移与无人值守升级

维护入口在 GUI、显示会话和信令初始化前运行，不启动服务或自动提权：

```text
CrossDesk.exe --identity-migration status --scope user
CrossDesk.exe --identity-migration reuse --scope user --server server.example:443 --device 123456789 --check
CrossDesk.exe --identity-migration reuse --scope user --server server.example:443 --device 123456789
```

Linux/macOS 使用实际 `crossdesk` 可执行文件路径。`status` 输出端点、旧 ID 和状态，不输出密码。请把例子中的端点和 ID 替换成状态输出的值；`--check` 只验证选择，不写文件。写入前须停止旧实例和自动重启监督器，运行用户必须与原配置所属用户一致。`reuse` 仅记录认证授权；需要注册新 ID 时显式使用 `new`，它可能改变其他设备连接所需的 ID/密码。已有端点映射不会被旧身份覆盖，历史、公共身份和已保存密码不作为迁移手段清空。

Windows 升级前可先解压新便携包，用其中的程序预检当前账号的旧安装版缓存：

```powershell
& "<新便携版 CrossDesk.exe 路径>" --identity-migration status --scope installed-user
```

`user` 跟随所运行程序的配置（便携版为自己的 `data`）；`installed-user` 明确选择当前账号的安装版缓存，也可用于 `reuse`/`new` 和 `--check`，不读取便携数据、不处理其他账号。旧版程序不认识这些新参数，必须使用新包中的程序。

Windows 共享主机需要在管理员终端使用 `--scope machine`，并先停止 CrossDeskService 和关闭 GUI。此范围修改机器级权威快照；两个用户范围都不会代替它。提权到另一个管理员账号后，用户范围指向该管理员的缓存，不能自动处理原账号或其他用户的配置。不要手工修改多个缓存副本。

退出码：`0` 无需确认/选择已验证或保存（查看输出的 `written` 字段）；`3` 等待明确确认；`2` 参数/平台范围错误；`4` 运行中的实例或服务阻止修改；`5` 需要管理员权限；`6` SYSTEM 无法代替原运行用户处理 `user` 范围；`1` 数据、目标失配或 IO/权限错误。用户范围操作不借用管理员权限访问用户控制的路径。密码恢复尚未完成时先用原版本完成恢复，不能通过删除缓存跳过。`authentication_attempted=false` 表示维护命令没有联网认证，并非服务端认证失败。

Windows 安装包会在替换文件前用包内新程序检查机器身份和安装账号的用户缓存，安装详细信息中可查看不含密码的端点/旧 ID/状态。需要确认而未授权时停止安装；也可以针对自己已确认的端点/旧 ID 显式传参，例如：

```powershell
& "<实际安装包路径>" /S "/IDENTITY_REUSE=server.example:443" "/IDENTITY_DEVICE=123456789"
```

`/IDENTITY_NEW=...` 替代 `/IDENTITY_REUSE=...` 表示明确允许新注册，不能同时传入。安装器只对需要迁移且端点/ID 匹配的配置保存选择，之后再恢复服务；存在另一个不匹配的待确认配置时拒绝继续。SYSTEM 部署只检查机器身份，不假装检查或修改其他用户缓存。不同账号提权、多用户配置需要管理员提前分别处理，检查通过不代表所有用户的配置都已迁移。

旧更新器可能已停止旧程序后才执行新安装包；检查拒绝时不覆盖旧二进制/身份，但仍可能有一次更新过程的断线。安装失败后的服务恢复、实际升级和认证上线必须按具体部署方式验收，不能把进程启动或服务 Running 当作上线。只有 CrossDesk 管理通道且没有已验证本机部署/恢复任务的设备应暂缓升级。保留旧备份不等于能恢复已被服务器删除的设备记录。

应用、服务和会话辅助程序须使用同一版本。旧版写入者不识别按服务器保存的身份表，可能丢弃机器快照中的这部分元数据。回退前停止所有写入者并保留整个配置的受保护备份；不要拼接单个凭据文件，也不要假定旧版能够恢复按服务器隔离的身份。
