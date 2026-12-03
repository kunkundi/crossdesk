# Relay policy ownership and cross-platform coverage

## Contract

The signaling server owns the session ICE endpoint/credential list. The native
SDK owns candidate policy and TURN registration:

- Automatic mode allows P2P and the TURN transports supplied by the server.
- Relay-only mode excludes local direct candidates but does not discard either
  advertised TURN transport. UDP-only remains UDP-only; TCP-only remains TCP-only.
- When both are advertised, libnice's existing relay candidate preference favors
  UDP over TCP. Candidate gathering/checks are concurrent; no new application
  timeout/retry ladder is introduced.
- A relay-only endpoint and an automatic endpoint can use a reachable host/relay
  or relay/relay pair. Automatic mode on one side does not override the other
  side's policy or make a host/host path possible.
- Explicit IP connections remain a separate, direct-only API and are unchanged.

## Owners and consumers

| Consumer | Application policy entry | Shared implementation |
| --- | --- | --- |
| Windows, macOS, Linux desktop | `ConfigCenter::SetForceRelay`, persisted/shared profile, common Slint UI | MiniRTC `PeerConnection`, `IceAgent`, libnice |
| HarmonyOS PC | Same desktop sources, included by `apps/harmony/desktop-port/CMakeLists.txt` | Same MiniRTC native target; no separate PC relay policy |
| Android controller | Settings → Force relay, snapshotted before native controller creation | JNI calls MiniRTC; Android's Xmake project includes the same submodule |
| iOS controller | Settings → Force relay, passed through the serial RTC queue | Objective-C++ calls MiniRTC; iOS build script compiles the same submodule |
| HarmonyOS phone/tablet | Settings → Force relay, passed with the native connect command | ArkUI/native bridge calls the same MiniRTC submodule |
| CLI | `--force-relay` for view/bridge/agent; `SessionOptions::force_relay` | CLI links MiniRTC; MCP invokes the native CLI backend |
| Native host serving a WebRTC browser | `DataChannelConnection` consumes the same connection policy and ICE list | libdatachannel using the patched libnice dependency |

All UI switches and CLI options default to automatic. The mobile switches are
stored in each platform's existing preferences and affect new sessions, not a live
connection. macOS and HarmonyOS PC inherit the shared desktop switch. MCP's
existing CLI invocations remain automatic unless they pass the CLI option; no
MCP protocol or Flutter migration is included.

A browser controller is a separate `crossdesk-web-client` repository. Its current
version-1 session parser passes the supplied transports to browser WebRTC with
`iceTransportPolicy: "all"`; browser ICE and VPN routing are not implemented by
MiniRTC/libnice. The host side of a browser connection is covered above. Native
UDP preference values must not be presented as browser-specific guarantees.

## Native change boundaries

`MiniRtcTurnForceUdpTcp` is appended to the SDK enum; existing numeric values and
explicit SDK UDP/TCP diagnostic modes retain their meanings. Desktop profiles
using old checkbox values 2/3 migrate to the server-directed relay-only mode.
The shared policy helpers are used by both native media and WebRTC host paths.

The libnice recipe applies the TURN/UDP route patch without an OS whitelist. Its
read-only package revision separates new artifacts from old dependency caches,
including isolated mobile caches. A temporary UDP connect determines the system
route's source address without sending data; the real TURN socket is unconnected,
so TURN ALTERNATE-SERVER replies still work. Direct/STUN host sockets keep their
interface binding. Missing proxy DNS/destination routes remain deployment errors,
not success fallbacks in the application.

## Observed relay transport

Network statistics display `Relay (UDP)` or `Relay (TCP)` using the **selected
local TURN allocation**, not the offered list, a candidate priority, or the
candidate's peer-side `UDP` transport. The outer VPN/proxy transport is independent.
A small libnice query reads the allocation's own `NiceRelayType`; the SDK appends
`relay_protocol` to the statistics snapshot, and each UI consumes that snapshot.

The label describes this endpoint's connection to TURN. If only the remote
endpoint uses TURN, the transport is not observable locally: the UI retains
`Relay` without guessing the peer's protocol or extending signaling/SDP. A direct
upgrade clears the field; reconnect/reset does not retain the previous label.
Rebuild SDK consumers together because the public statistics struct grew.

## Reproducible validation and boundaries

- `xmake build force_relay_settings_test turn_policy_test turn_relay_probe` builds
  the desktop profile contract, shared SDK contract and actual libnice fixture.
- `xmake build net_traffic_stats_cache_test` checks protocol propagation, reset and reuse.
- Existing Android/iOS/Harmony statistics tests cover protocol display. Harmony
  lifecycle tests check the persisted switch reaches the next connect command.
- Run `force_relay_settings_test` with a new temporary directory, not a real
  profile. It tests checkbox transitions, existing-profile migration, shared
  settings, invalid values, failed writes and successful recovery.
- `turn_policy_test` covers UDP-only, TCP-only, both, automatic/relay-only policy,
  retained explicit SDK policies and validation before narrowing integer values.
- See `deps/submodules/minirtc/tests/ice/README.md` for the isolated real-Coturn
  matrix, including UDP preference, TCP fallback, no unadvertised transport,
  P2P, recovery and ALTERNATE-SERVER.
- Use the platform's existing build command/CI with the updated submodule.
  Android/iOS include recipe/patch hashes in their dependency cache keys. An old
  installed SDK binary is not validation of the newly compiled source.

Source coverage, target compilation, protocol tests, and actual screen/input
acceptance are separate gates. A Linux network-namespace run is not an iOS,
macOS, Android or HarmonyOS runtime test; a skipped platform test is not a pass.
