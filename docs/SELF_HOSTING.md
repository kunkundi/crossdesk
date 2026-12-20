# 自托管服务器

[返回 README](README_ZH.md) · [English](SELF_HOSTING_EN.md)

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

1. 打开主窗口或 DeskHub 的 **设置 → 常规 → 信令服务器**，点击 **管理 → 添加**。
2. 填写可选名称、服务器地址和信令端口。可以填写域名、IP、带路径的地址或 HTTPS/WSS URL。显式端口优先，例如 `wss://rd.example.com:443/team`。客户端始终通过 WSS 连接，反向代理须将该路径转发到信令服务。
3. 保存条目，回到设置后选中目标，再点外层的 **保存**。只添加条目不会发起连接。取消外层设置会丢弃列表编辑。
4. 控制端和被控端须选用同一服务器。结束远控会话并完成改密后再切换。新服务器认证失败时客户端会尝试恢复原连接。

每个自建服务器单独保存本机身份。切回公共服务器或之前用过的地址时，核对客户端显示的 ID。移除条目会保留凭据和历史，需先切离当前服务器才能移除它。

### 从旧版本升级

旧版自建 ID 没有签发地址。仅当确认提示中的服务器签发了该 ID 时，才选择 **使用旧 ID 登录**。也可以为目标注册新 ID 或取消。若同一地址重建了数据库，服务器拒绝原 ID 后可重试或注册新 ID。新注册成功后，控制端需改用新 ID 和密码。

无人值守设备应在升级前保留本地或备用访问方式，并备份完整的[设备身份](CONNECTIONS.md#backup)。没有交互界面时，可提前在实际注册进程的缓存目录创建仅该账户可读写的 `server-approval` 文件。文件只写一行旧 ID、一个空格和规范化端点，例如 `123456789 rd.example.com:443/team`，不要填写密码。主机名用小写，路径区分大小写。只有两者同时匹配才会消费该文件并尝试登录。Windows 后台主机使用 `%ProgramData%\CrossDeskUnattended\host`，Linux 默认使用 `~/.cache/CrossDesk`。未确认时保留旧凭据并等待选择。

## 3. 配置信任证书

客户端系统必须信任信令服务器的 TLS 证书。使用受信任 CA 签发的证书时，按服务端说明配置证书链。使用自签证书时，在客户端信任自己部署的根证书。

升级前请检查服务器证书的使用者备用名称（SAN）。客户端填写域名时，需要匹配的 DNS 名称（`dNSName`）。填写 IPv4 或 IPv6 地址时，需要对应的 IP 地址（`iPAddress`）。如果旧证书只在通用名称（CN）中填写了服务器地址，请先换发带有相应 SAN 的证书。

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
