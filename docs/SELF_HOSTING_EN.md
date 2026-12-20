# Self-hosting

[Back to README](../README.md) · [中文](SELF_HOSTING.md)

Signaling and TURN deployment are maintained in [CrossDesk Server](https://github.com/kunkundi/crossdesk-server). Use matching server configuration files from the same release. This guide focuses on deployment entry points and the current client UI.

Using the public CrossDesk service does not require deploying a server. Continue here if you want both devices to use your own service. Update the server before upgrading to clients that require device identity authentication, then configure both ends with the same server address and port.

## 1. Deploy the server

These steps target a Linux server with Docker Engine and the Compose plugin installed. Confirm that `docker compose version` works. The current Compose deployment uses host networking and runs signaling and Coturn separately.

Follow the [server deployment guide](https://github.com/kunkundi/crossdesk-server#运行服务). Download `compose.yaml` and `env.example` from its [Releases](https://github.com/kunkundi/crossdesk-server/releases) into one directory and run there:

```bash
cp env.example .env
```

Edit `.env` in a text editor and complete these values before starting the services. The repository also provides an [environment example](https://github.com/kunkundi/crossdesk-server/blob/admin-dashboard/.env.example).

| Variable | Value |
| --- | --- |
| `CROSSDESK_IMAGE` | A fixed release tag matching the configuration |
| `EXTERNAL_IP` / `INTERNAL_IP` | Your actual public / private server IPs |
| `CROSSDESK_SERVER_PORT` | Signaling port, e.g. `9099` |
| `COTURN_PORT` | Relay port, e.g. `3478` |
| `MIN_PORT` / `MAX_PORT` | TURN media port range |
| `COTURN_AUTH_SECRET` | Secret shared by signaling and Coturn; never enter it in clients |
| `COTURN_STATELESS_NONCE_SECRET` | A separately generated, persistent nonce secret |
| `CROSSDESK_DATA_DIR` / `CROSSDESK_LOG_DIR` | Persistent data, certificate, and log locations |

Generate each secret separately with `openssl rand -hex 32`. Allow signaling TCP, relay TCP/UDP, and the selected media UDP range through the firewall and cloud security group. Mounts and networking are defined in the [official Compose file](https://github.com/kunkundi/crossdesk-server/blob/admin-dashboard/compose.yaml).

After saving the configuration, validate it and start the services:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d
sudo docker compose ps
```

## 2. Configure desktop clients

For a self-signed deployment, complete the [certificate trust steps](#3-trust-the-tls-certificate) on both clients before checking their connection status.

1. In the main window or DeskHub, open **Settings → General → Signaling server → Manage → Add**.
2. Enter an optional label, the address and the signaling port. The address can be a hostname, IP, path or HTTPS/WSS URL. An explicit port in a URL such as `wss://rd.example.com:443/team` takes precedence. Connections always use WSS. Configure the reverse proxy to forward the specified path to the signaling service.
3. Save the entry, select it in Settings, then click **Save**. Adding an entry alone does not connect. Canceling Settings discards list edits.
4. Use the same server on both devices. Finish remote sessions and password changes before switching. If authentication fails, the client attempts to reconnect to the original server.

Each server has its own device identity. Removing an entry keeps its credentials and history. Switch away from the active server before removing it.

### Upgrading a self-hosted device

Older versions did not record which server issued an ID. Choose **Use previous ID** only if the displayed address issued that ID. You can also register a new ID or cancel. If the server database was rebuilt, you can retry after rejection or register again. Update the controller with the new ID and password after registration succeeds.

Before upgrading an unattended host, back up the full identity and arrange alternate access. To authorize reuse without an interactive console, create a private file named `server-approval` in the registration owner's cache. Enter only the old ID, a space and the exact normalized endpoint on one line, for example `123456789 rd.example.com:443/team`. Use a lowercase host and preserve path case. Omit the password. The client consumes the file only for a matching ID and endpoint. The Windows background host uses `%ProgramData%\CrossDeskUnattended\host`. Linux defaults to `~/.cache/CrossDesk`. Without confirmation, the host waits for a decision.

## 3. Trust the TLS certificate

The client OS must trust the signaling server's certificate. For a public CA certificate, configure the server's certificate chain as instructed by the server project. For a self-signed deployment, trust the root certificate belonging to your own server.

Before upgrading, check the server certificate's Subject Alternative Name (SAN) extension. A configured hostname must match a DNS entry (`dNSName`). An IPv4 or IPv6 address must match an IP entry (`iPAddress`). If the server address appears only in the Common Name (CN), replace the certificate with one that includes the appropriate SAN before upgrading.

The default certificate generator includes only `EXTERNAL_IP` in the certificate's subject alternative name. Use that IP in the client, or supply a certificate covering your custom domain. The startup script reuses existing certificates across image upgrades and IP changes in `.env`. If iOS rejects a 3650-day server certificate from the old generator, replace it and trust the new root on each device. [Server certificate replacement steps](https://github.com/kunkundi/crossdesk-server/blob/HEAD/docs/DEPLOYMENT_EN.md#certificate-rotation)

Default certificates are stored in the data directory's `certs/` folder. Copy your server's `api.crossdesk.cn_root.crt` to the client and run the relevant command. Do not trust a root certificate from an unknown source.

**Windows — administrator PowerShell:**

```powershell
certutil -addstore "Root" "C:\path\to\api.crossdesk.cn_root.crt"
```

**Ubuntu / Debian:**

```bash
sudo cp /path/to/api.crossdesk.cn_root.crt /usr/local/share/ca-certificates/
sudo update-ca-certificates
```

**macOS:**

```bash
sudo security add-trusted-cert -d -r trustRoot \
  -k /Library/Keychains/System.keychain /path/to/api.crossdesk.cn_root.crt
```

Reopen the client afterwards. Self-signed certificates still support encryption; correct root trust and hostname verification are required.

## 4. Web and iOS

- **Web:** configure your signaling endpoint following the [Web Client project](https://github.com/kunkundi/crossdesk-web-client). The browser must trust its certificate; do not disable TLS verification to work around certificate errors.
- **iOS:** enter the signaling host, signaling port, and STUN/TURN port under **Settings → Server**, then apply. After manually installing the root certificate profile, open **Settings → General → About → Certificate Trust Settings** on the device and enable full trust for that root.

## Troubleshooting order

- **Server disconnected / TLS error:** check the host, signaling port, certificate dates, certificate hostname, and root trust.
- **Server connected, device offline:** confirm both clients use the same server, keep the host running, and copy its current ID again.
- **P2P failed:** check the relay setting, Coturn status, relay/media ports, and compatibility between client and server versions.
- **Environment changes ignored:** run `sudo docker compose up -d` from the configuration directory. Restarting existing containers alone does not apply changed environment variables.

See the [server maintenance documentation](https://github.com/kunkundi/crossdesk-server) for logs, backups, and migration.

### Force relay and server-issued transports

With **Force Relay** off, direct ICE candidates remain available and TURN is a fallback. With it on, local candidates are relay-only, using the transports issued by the signaling server: UDP-only stays UDP, TCP-only stays TCP, and both allow UDP-preferred ICE with TCP fallback. This switch does not impose a second protocol list. An automatic peer can connect to a relay-only peer using a viable host/relay or relay/relay pair; a host/host path requires both peers to allow direct candidates.

Existing desktop profiles retain their fixed transports, `turn_mode=2` for UDP and `turn_mode=3` for TCP. To follow the server, toggle Force relay off and on or select `settings set turn relay` in the headless console. The console also supports `settings set turn udp` and `settings set turn tcp` for fixed transports. A full-session HTTP proxy requires TURN/TCP.

The TURN/UDP system-route fix does not configure a proxy's DNS. A TUIC proxy that requires a real destination IP still needs a valid DNS/local-host answer and matching server-side UDP routing. Fake-IP mapping alone is not such an answer.

See [cross-platform relay policy ownership](RELAY_POLICY.md) for shared desktop/macOS/Harmony PC settings, the mobile switch and CLI `--force-relay` option, and the separate browser WebRTC boundary.
