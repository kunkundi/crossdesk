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

1. Disconnect existing sessions and open **☰ → Settings**.
2. Scroll down and click **Edit** in the **Self-Hosted Config** row.
3. Enter **Server Address** and **Signal Service Port**, then confirm. The address accepts a hostname or IP (such as `my-server.example.com`), a signaling path (such as `my-server.example.com/signal-path`), or an `https://` / `wss://` URL. An explicit URL port takes precedence; otherwise the separate signaling port is used. Connections always use WSS. Paths must be routed to the signaling WebSocket service by your reverse proxy; an ordinary web page is not a signaling endpoint.
4. Enable the switch beside **Self-Hosted Config**, then click **Save** in the parent settings window.
5. Configure both the controller and host this way. Once both report a server connection, connect using the host's currently displayed ID.

<p align="center">
  <img src="images/desktop-self-hosted-en.png" width="720" alt="Current Slint self-hosting dialog for server address and signaling port" />
</p>

Recheck the device ID after changing servers. Device identities belong to their server; do not assume an old ID carries over.

The desktop client keeps self-hosted identities by signaling host, effective port, and WebSocket route, and restores the corresponding identity when returning to a server. It uses the existing address normalization rules for hostname case, trailing dots, equivalent IPv6 literals, and explicit URL ports. Routes remain case-sensitive. The public-server identity is kept separately.

Legacy caches do not record the issuing server. The client preserves the unscoped credential. When the current server has no saved identity, it waits for a local user or administrator to select "Confirm old device identity" in the status bar. The dialog shows the server endpoint and old ID: explicitly reuse the old ID for this server (binding it only after successful authentication), or register a new ID while keeping the old backup. Canceling or leaving the choice unresolved continues waiting without automatic registration. Unattended devices may remain offline after upgrading until local confirmation; arrange local access before upgrading. If you choose a new ID, update the ID and password used by other devices. Reusing the old ID requires the original server record and normal authentication; keeping a backup does not guarantee authentication succeeds.

An unreadable or invalid identity table stops connection attempts while keeping the files. Password errors, TLS errors, and network outages do not delete identities.

## 3. Trust the TLS certificate

The signaling certificate must cover the configured hostname/IP and be trusted by the client OS. For a public CA certificate, configure the server's certificate chain as instructed by the server project. For a self-signed deployment, trust the root certificate belonging to your own server.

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

## Offline migration and unattended upgrades

The maintenance entry runs before GUI, display and signaling initialization, without starting services or elevating automatically:

```text
CrossDesk.exe --identity-migration status --scope user
CrossDesk.exe --identity-migration reuse --scope user --server server.example:443 --device 123456789 --check
CrossDesk.exe --identity-migration reuse --scope user --server server.example:443 --device 123456789
```

On Linux/macOS use the actual `crossdesk` executable path. Status returns the endpoint, old ID and state without passwords. Replace the example endpoint/ID with the local output. `--check` validates without writing. Before saving, stop the old instance and supervisor and use the original runtime user. Reuse records consent to authenticate; explicit `new` permits registration and may change the ID/password used by controllers. Existing endpoint mappings, public identity, history and saved passwords are retained.

Before upgrading Windows, extract the new portable package and use its executable to inspect the current account's old installed profile:

```powershell
& "<new portable CrossDesk.exe path>" --identity-migration status --scope installed-user
```

`user` follows the executable's profile (its own `data` in a portable build); `installed-user` explicitly selects the current account's installed cache. The latter also supports `reuse`/`new` and `--check`, without selecting portable data or another account. Old executables do not recognize these new arguments; use the new package's program.

For the Windows shared host, use an administrator terminal and `--scope machine` after stopping CrossDeskService and closing the GUI. This updates the authoritative machine snapshot; neither user scope is a substitute. Elevating as a different administrator changes the user profile being checked. Other users' profiles require separate preparation; do not edit multiple cache copies manually.

Exit codes: 0 means no confirmation needed or a choice validated/saved (see `written`); 3 means confirmation required; 2 invalid arguments/platform scope; 4 an active instance/service blocks writing; 5 administrator required; 6 SYSTEM cannot substitute for the original user in user scope; 1 data/target/IO/permission failure. User scope does not borrow administrator rights to access user-controlled paths. Finish pending password recovery with the old version rather than deleting caches. `authentication_attempted=false` means no authentication was attempted by maintenance, not server rejection.

Before replacing files, the Windows installer uses its bundled new program to check the machine identity and the installing account's user cache. Installation details show the redacted endpoint/old-ID/state summary. An unconfirmed profile blocks installation unless explicitly authorized, for example:

```powershell
& "<actual installer path>" /S "/IDENTITY_REUSE=server.example:443" "/IDENTITY_DEVICE=123456789"
```

Use `/IDENTITY_NEW=...` instead of reuse only to explicitly permit registration; the two options are mutually exclusive. Every pending checked profile must match the supplied endpoint/ID. Choices are saved before service restart. SYSTEM deployments check only the machine identity and do not claim to check or modify other users' caches. Different-account elevation and multi-user profiles need separate preparation; a successful check does not mean every user's profile was migrated.

An old updater may already have stopped the application before running this installer. Rejection preserves old binaries/identity but can still cause an update interruption. Installation failure recovery and authenticated return to service require deployment-specific validation; process startup or SCM Running does not prove signaling authentication. Postpone upgrades on CrossDesk-only devices without a verified local deployment/recovery job. A retained credential cannot restore a device record deleted from the server.

Keep application, service and session-helper binaries at the same version. Older writers do not understand the server identity table and can discard its machine-snapshot metadata. Before rollback, stop all writers and retain a protected backup of the entire profile; do not merge individual credential files or assume an older version can restore scoped identities.
