# IP-only desktop regression checks

Run from the repository root. The native targets do not start CrossDesk or make network requests:

```sh
xmake build desktop_ip_policy_test
xmake run desktop_ip_policy_test
# Linux or macOS: use the real ConfigCenter, SimpleIni and MiniRTC address parser.
xmake build desktop_ip_config_test
xmake run desktop_ip_config_test
python3 localization/generate.py --check
```

`desktop_ip_policy_test` exercises the managed frontend's acknowledgement state (including an old host, stale heartbeats, disk-write rejection and disconnect) and checks the wiring of the actual RTC entry points. `desktop_ip_config_test` checks legacy defaults, a temporary profile's save/reload/restore, failed writes, and the serialized SYSTEM snapshot. A stale generic config message cannot turn ID back on. These tests are not media-transport tests.

## Isolated transport acceptance

Use disposable desktop VMs with a host-only virtual switch, or Linux graphical test instances in isolated network namespaces. Do not give the test instances an Internet route or real Tailscale credentials. LAN direct does not accept loopback: use two usable test IPs on the virtual subnet (for example `192.0.2.10` and `192.0.2.11`). To exercise the ID side, use a test-only compatible signaling server and trusted certificate in the isolated network, with fresh profiles and disposable credentials. Collect TCP connection counts and the server's sign-in/Join events; do not assert the ID setting by looking only at the GUI.

1. **Default and active sessions.** Open a legacy profile with no `ip_direct_only` key. Confirm ID signaling works and the separate IP listener is available. Establish both an ID and an IP session, including each direction where practical. Start one additional ID connection that is still negotiating.
2. **Switch to IP only.** Enable it in Settings and read the disconnect notice before saving. Wait for the confirmed status. The existing and negotiating ID sessions should end. Existing IP traffic, port, password, and trusted-device setting should stay unchanged. Try a new ID Join from the test server and outgoing ID actions through the main window or DeskHub. No ID peer or new effective session should appear. The server can take time to show an expired/offline presence record.
3. **Local authentication.** From the controller on the isolated subnet, attempt a new direct IP connection with an incorrect password, then the existing correct password. When trusted-device-only is on, verify a correctly authenticated but unpaired controller remains blocked and a paired one succeeds. Use fresh test profiles to avoid affecting normal rate limits. Repeat on a separate virtual interface to cover the all-interface VPN case; this does not constitute an actual Tailscale test.
4. **Restart and restore.** Close and restart the test GUI with the same profile, and check that the test ID server sees no WSS connections or registration. For the Linux graphical watchdog, use an abnormal exit in the disposable test instance and check the relaunched GUI; the same profile used by the terminal headless entry must exit without ID. Clear the option and save; ID should reconnect with the saved test identity and endpoint, without stopping LAN. A first launch with an IP-only test config must not allocate an ID.
5. **Windows installed Release with a persistent host.** Repeat on a disposable Windows VM with the service and GUI from the same build. Verify the RTC owner is the SYSTEM host both with boot startup enabled and when a previously configured host runs only while the GUI is attached. Interrupt the host pipe before saving: a missing confirmation must not be shown as success. Reconnect and verify the policy shown matches the protected snapshot. With IP-only confirmed, restart the service and reboot/log off. There must be no pre-login ID or IP remote entry. Once the GUI returns, the existing IP profile should be available. Clear IP-only and confirm the saved ID works again. An older host that does not report the policy must not accept or appear to confirm the setting.

An isolated network may still show an attempted independent version check; filter observations to the test signaling endpoint. Do not mistake update traffic for ID registration.
