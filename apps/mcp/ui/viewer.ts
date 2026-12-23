import type { App } from "@modelcontextprotocol/ext-apps";
import { resolveLocale } from "../src/locale.js";
import { en } from "./locales/en.js";
import { ja } from "./locales/ja.js";
import { ru } from "./locales/ru.js";
import { tr } from "./locales/tr.js";
import { vi } from "./locales/vi.js";
import { zhCN } from "./locales/zh-CN.js";
import "./viewer.css";
import { AudioPlayer } from "./audio-player.js";
import { HumanInput } from "./human-input.js";
import { VideoPlayer, type FrameInfo } from "./video-player.js";
import { PreviewPlayer } from "./preview-player.js";

declare const CROSSDESK_APPS: boolean;
declare const CROSSDESK_LOGO: string;
declare const CROSSDESK_MCP_VERSION: string;
type Data = Record<string, any>;
type Invoke = (name: string, args?: Data) => Promise<Data>;
const locale = resolveLocale(navigator.languages?.length ? navigator.languages : [navigator.language || ""]);
document.documentElement.lang = locale;
const t = { en, ja, ru, tr, vi, "zh-CN": zhCN }[locale];
const messages: Record<string, string> = {
  ...t.errors,
  lan_dns_timeout: t.errors.lan_dns_failed,
  lan_unsupported_network_path: t.errors.lan_ice_timeout,
};
const unlockStates: Record<string, string> = t.unlockStates;
const icons = {
  monitor: '<rect x="3" y="4" width="18" height="12" rx="2"/><path d="M8 20h8m-4-4v4"/>',
  info: '<circle cx="12" cy="12" r="9"/><path d="M12 11v6m0-10v1"/>',
  volume: '<path d="m11 4-6 5H2v6h3l6 5V4Zm4 4a6 6 0 0 1 0 8m3-11a10 10 0 0 1 0 14"/>',
  mouse: '<rect x="6" y="2" width="12" height="20" rx="6"/><path d="M12 2v6"/>',
  wheel: '<rect x="1" y="3" width="12" height="18" rx="6"/><path d="M7 6v4M19 4v16M16 7l3-3 3 3M16 17l3 3 3-3"/>',
  pause: '<path d="M8 5v14m8-14v14"/>',
  power: '<path d="M12 2v10m6-7a9 9 0 1 1-12 0"/>',
  expand: '<path d="M8 3H3v5m13-5h5v5M3 16v5h5m13-5v5h-5"/>',
  arrow: '<path d="M4 12h16m-6-6 6 6-6 6"/>',
  more: '<circle cx="5" cy="12" r="1"/><circle cx="12" cy="12" r="1"/><circle cx="19" cy="12" r="1"/>',
};
const icon = (name: keyof typeof icons) => `<svg class="icon icon-${name}" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${icons[name]}</svg>`;
const root = document.querySelector<HTMLDivElement>("#app")!;
root.innerHTML = `
<header class="app-header">
  <div class="brand"><img class="brand-logo" src="${CROSSDESK_LOGO}" alt="" width="24" height="24"><h1>CrossDesk</h1><span class="brand-context">${t.agentSession}</span></div>
  <div class="header-right"><button id="details-toggle" class="quiet" aria-expanded="false" aria-controls="sidebar">${icon("info")}<span id="details-label">${t.sessionDetails}</span></button><span class="connection" id="connection" role="status"><span id="connection-label">${t.waitingForConnection}</span></span></div>
</header>
<div id="error" role="alert" hidden></div>
<main>
  <button id="details-backdrop" class="details-backdrop" aria-label="${t.closeDetails}" tabindex="-1" hidden></button>
  <aside id="sidebar" aria-labelledby="sidebar-title">
    <div class="sidebar-heading"><h2 id="sidebar-title">${t.authorizeAgent}</h2><button id="details-close" class="quiet icon-button" aria-label="${t.closeDetails}">×</button></div>
    <div id="connect-form" role="form" aria-label="${t.connectRemote}">
      <p class="authorization-note">${t.authorizationNote}</p>
      <fieldset id="connection-fields">
        <label for="device">${t.device}</label><select id="device"><option value="">${t.newDevice}</option></select>
        <div id="new-device">
          <label for="transport">${t.transport}</label><select id="transport"><option value="id">${t.transportId}</option><option value="lan">${t.transportLan}</option></select>
          <div id="id-fields">
            <label for="device-id">${t.deviceId}</label><input id="device-id" inputmode="numeric" autocomplete="off" placeholder="${t.deviceIdHint}" maxlength="11">
          </div>
          <div id="lan-fields" hidden>
            <label for="lan-endpoint">${t.lanEndpoint}</label><input id="lan-endpoint" autocomplete="off" maxlength="512" placeholder="${t.lanEndpointHint}">
          </div>
        </div>
        <label for="password">${t.accessPassword}</label><div class="password-field"><input id="password" type="password" autocomplete="off" maxlength="256" placeholder="${t.passwordHint}" aria-describedby="password-description"><button type="button" id="password-toggle" aria-label="${t.showPassword}" aria-pressed="false">${t.show}</button></div>
        <p class="field-hint" id="password-description"></p>
        <label for="mode">${t.permissions}</label><select id="mode" aria-describedby="mode-description"><option value="observe">${t.observeMode}</option><option value="control">${t.controlMode}</option></select>
        <p class="field-hint" id="mode-description">${t.observeHint}</p>
        <details class="preferences"><summary>${t.preferences}</summary>
          <div id="new-device-label"><label for="label">${t.deviceLabel} <span class="optional">${t.optional}</span></label><input id="label" placeholder="${t.labelHint}" maxlength="80"></div>
          <div class="checks">
            <label><input id="save" type="checkbox"><span>${t.saveDevice}</span></label>
            <label><input id="remember" type="checkbox" disabled><span>${t.rememberPassword}<small>${t.passwordStorage}</small></span></label>
            <label><input id="remember-unlock" type="checkbox" disabled><span>${t.rememberUnlock}<small>${t.unlockStorage}</small></span></label>
            <label><input id="authorize" type="checkbox" disabled><span>${t.authorizeFuture}<small>${t.reusePermissions}</small></span></label>
          </div>
          <div id="saved-unlock-field" hidden><label for="saved-unlock-password">${t.systemPassword}</label><input id="saved-unlock-password" type="password" autocomplete="off" maxlength="256"></div>
        </details>
        <details id="advanced"><summary>${t.advanced}</summary>
          <div id="server-field"><label for="server">${t.server}</label><input id="server" value="api.crossdesk.cn" autocomplete="off"></div>
          <div class="row"><div id="port-field"><label for="port">${t.port}</label><input id="port" type="number" min="1" max="65535" value="9099"></div><div><label for="display">${t.displayIndex}</label><input id="display" type="number" min="0" max="63" value="0"></div></div>
        </details>
      </fieldset>
      <button id="connect" type="button" class="primary" disabled><span id="connect-label">${t.connect}</span>${icon("arrow")}</button>
      <p class="privacy">${t.privacy}</p>
    </div>
    <div id="session-card" hidden>
      <div class="device-card"><div class="device-icon">${icon("monitor")}</div><div class="device-identity"><strong id="session-device">${t.remoteComputer}</strong><span id="session-platform">${t.connected}</span></div></div>
      <dl class="session-details"><div id="session-device-id-row" hidden><dt>${t.deviceId}</dt><dd id="session-device-id"></dd></div>
        <div id="session-key-row" hidden><dt>${t.lanFingerprint}</dt><dd id="session-key"></dd></div>
        <div><dt>${t.access}</dt><dd id="session-access"></dd></div><div><dt>${t.display}</dt><dd id="session-display"></dd></div><div><dt>${t.agentStatus}</dt><dd id="session-agent"></dd></div><div><dt>${t.lockPassword}</dt><dd id="session-unlock-credential"></dd></div><div id="session-unlock-row" hidden><dt>${t.unlockStatus}</dt><dd class="session-unlock-details"><span id="session-unlock-state"></span></dd></div></dl>
      <label class="check"><input id="recovery" type="checkbox"><span>${t.autoReconnect}</span></label>
      <p class="session-note">${t.sessionNote}</p>
    </div>
  </aside>
  <section class="workspace" aria-label="${t.workspace}">
    <div class="viewer-card">
      <div class="viewer-toolbar">
        <div class="viewer-title"><h2 id="device-name">${t.remoteScreen}</h2><span id="agent-state" role="status">${t.waitingForAccess}</span></div>
        <div class="viewer-controls">
          <button id="return-agent" class="soft" hidden>${icon("arrow")}<span>${t.returnAgent}</span></button>
          <button id="pause" title="${t.pauseControl}" hidden disabled>${icon("pause")}<span id="pause-label">${t.pauseAgent}</span></button>
          <button id="more-toggle" class="quiet icon-button" aria-label="${t.options}" title="${t.options}" aria-expanded="false" aria-controls="session-menu" aria-haspopup="dialog">${icon("more")}</button>
        </div>
      </div>
      <div id="attention" class="attention" role="status" hidden><span>${t.waitingForUnlock}</span><button id="unlock-open" type="button" hidden>${t.enterPassword}</button></div>
      <div class="screen" id="screen">
        <canvas id="frame" role="img" aria-label="${t.liveScreen}" hidden></canvas>
        <canvas id="agent-cursor" aria-hidden="true"></canvas>
        <textarea id="remote-input" aria-label="${t.remoteInput}" autocomplete="off" autocapitalize="off" spellcheck="false"></textarea>
        <div class="control-halo" aria-hidden="true"></div>
        <div id="empty"><div class="empty-icon">${icon("monitor")}</div><h3 id="empty-title">${t.noDevice}</h3><p id="empty-description">${t.chooseDevice}</p></div>
        <div class="stale" id="stale" role="status" hidden>${t.stale}</div>
      </div>
      <div class="telemetry"><span id="video-state">${t.idle}</span><div class="stream-metrics"><span id="resolution">—</span><span id="fps">—</span></div><span id="session-info">${t.waitingForDevice}</span></div>
    </div>
    <div class="video-options"><button id="video-retry" hidden>${t.reloadVideo}</button><button id="video-browser" hidden>${t.watchInBrowser}</button></div>
    <p id="panel-status" class="panel-status" role="status" hidden></p>
  </section>
</main>
<div id="session-menu" class="session-menu" role="dialog" aria-label="${t.options}" hidden>
  <p class="menu-caption">${t.menuCaption}</p>
  <button id="focus-view" class="quiet" aria-label="${t.expand}" aria-pressed="false" disabled>${icon("expand")}<span id="focus-label">${t.expand}</span></button>
  <button id="take-over" class="quiet" disabled>${icon("mouse")}<span id="take-over-label">${t.takeOver}</span></button>
  <button id="invert-wheel" class="quiet" aria-pressed="false" hidden>${icon("wheel")}<span>${t.invertWheel}</span></button>
  <div class="menu-audio"><button id="audio-play" class="quiet" aria-label="${t.playAudio}" aria-pressed="false" disabled>${icon("volume")}<span id="audio-label">${t.playAudio}</span></button><label class="audio-volume"><span>${t.volume}</span><input id="audio-volume" type="range" min="0" max="1" step="0.05" value="1" disabled></label></div>
  <button id="disconnect" class="quiet danger" disabled>${icon("power")}<span>${t.disconnect}</span></button>
  <p class="menu-note">${t.disconnectNote}</p>
</div>
<dialog id="unlock-dialog" class="unlock-dialog" aria-labelledby="unlock-title" aria-describedby="unlock-status">
  <div class="unlock-dialog-header"><h2 id="unlock-title">${t.unlockComputer}</h2><button id="unlock-close" type="button" aria-label="${t.closeUnlock}">×</button></div>
  <p id="unlock-status" role="status"></p>
  <form id="unlock-form">
    <label for="unlock-password">${t.systemPassword}</label><input id="unlock-password" type="password" autocomplete="off" maxlength="256" required autofocus>
    <div class="checks"><label><input id="unlock-remember" type="checkbox"><span>${t.rememberForUnlock}<small>${t.unlockStorage}</small></span></label></div>
    <div class="unlock-buttons"><button id="unlock-submit" class="primary" type="submit">${t.unlock}</button><button id="unlock-cancel" type="button">${t.cancelUnlock}</button></div>
  </form>
</dialog>
<div id="unlock-toast" class="unlock-toast" role="status" hidden><div><strong id="unlock-toast-title"></strong><p id="unlock-toast-message"></p></div><button id="unlock-toast-close" type="button" aria-label="${t.dismissUnlock}">×</button></div>`;
const element = <T extends HTMLElement = HTMLElement>(id: string) =>
  document.getElementById(id) as T;
const input = (id: string) => element<HTMLInputElement>(id);
const select = (id: string) => element<HTMLSelectElement>(id);
let invoke: Invoke;
let app: App | undefined;
let context: Data | undefined;
let status: Data = {};
let savedDevices: Data[] = [];
let controlBusy = false;
let unlockBusy = false;
let unlockRequestId: string | undefined;
let unlockSessionId: string | undefined;
let unlockState: string | undefined;
let unlockError = "";
let unlockToastTimer: ReturnType<typeof setTimeout> | undefined;
let disconnectedByUser = false;
let frameSize = "", frameRate = "";
let player: VideoPlayer | PreviewPlayer | undefined;
let usePreview = false;
let videoStarting = false, videoFailed = false, videoEpoch = 0;
let videoSession: string | undefined;
let videoGeneration: number | undefined;
const firstFrameRetryDelaysMs = [1000, 2000];
let videoRetryCount = 0, videoRetryAt = 0;
let imageAt = 0;
let busy = false,
  polling = false,
  started = false;
const audioPlayer = new AudioPlayer();
const humanInput = new HumanInput(element("screen"), element<HTMLTextAreaElement>("remote-input"),
  (args) => invoke("input", args), showError);
const invertWheel = element<HTMLButtonElement>("invert-wheel");
function ownsInput() { return status.control_owner === "human" && status.human_view === context?.view_id; }
function text(id: string, value: string) {
  if (element(id).textContent !== value) element(id).textContent = value;
}
function platformName(platform?: string) {
  return ({ macos: "macOS", windows: "Windows", linux: "Linux", android: "Android", ios: "iOS" } as Record<string, string>)[platform ?? ""] ?? t.remoteComputer;
}
function resetMetrics() {
  humanInput.setFrame(undefined);
  imageAt = 0;
  frameSize = frameRate = "";
  text("resolution", "—");
  text("fps", "—");
  element<HTMLButtonElement>("focus-view").disabled = true;
}
function setFocus(focused: boolean) {
  root.classList.toggle("focus-mode", focused);
  const button = element<HTMLButtonElement>("focus-view");
  const label = focused ? t.restore : t.expand;
  text("focus-label", label);
  if (focused) setDetails(false);
  button.setAttribute("aria-pressed", String(focused));
  button.setAttribute("aria-label", label);
  button.title = label;
}
function setDetails(open: boolean) {
  const restoreFocus = !open && root.classList.contains("details-open") &&
    element("sidebar").contains(document.activeElement);
  root.classList.toggle("details-open", open);
  element("details-backdrop").hidden = !open;
  element("details-toggle").setAttribute("aria-expanded", String(open));
  text("details-label", open ? t.hideDetails : t.sessionDetails);
  if (open) { setSessionMenu(false, false); element("details-close").focus(); }
  else if (restoreFocus && !root.classList.contains("focus-mode")) element("details-toggle").focus();
}
function positionSessionMenu() {
  const menu = element("session-menu");
  const rect = element("more-toggle").getBoundingClientRect();
  menu.style.top = `${Math.max(8, Math.min(rect.bottom + 6, window.innerHeight - menu.offsetHeight - 8))}px`;
  menu.style.right = `${Math.max(8, window.innerWidth - rect.right)}px`;
}
function setSessionMenu(open: boolean, restoreFocus = true) {
  const menu = element("session-menu");
  const hadFocus = menu.contains(document.activeElement);
  menu.hidden = !open;
  element("more-toggle").setAttribute("aria-expanded", String(open));
  if (open) {
    setDetails(false);
    positionSessionMenu();
    menu.querySelector<HTMLButtonElement>("button:not(:disabled):not([hidden])")?.focus();
  } else if (restoreFocus && hadFocus) element("more-toggle").focus();
}
element("details-toggle").onclick = () => setDetails(!root.classList.contains("details-open"));
element("details-close").onclick = element("details-backdrop").onclick = () => setDetails(false);
element("more-toggle").onclick = () => setSessionMenu(element("session-menu").hidden);
element("focus-view").onclick = () => {
  setSessionMenu(false);
  setFocus(!root.classList.contains("focus-mode"));
};
document.addEventListener("pointerdown", (event) => {
  if (!element("session-menu").hidden && event.target instanceof Node &&
      !element("session-menu").contains(event.target) && !element("more-toggle").contains(event.target))
    setSessionMenu(false, false);
});
document.addEventListener("focusin", (event) => {
  if (!element("session-menu").hidden && event.target instanceof Node &&
      !element("session-menu").contains(event.target) && !element("more-toggle").contains(event.target))
    setSessionMenu(false, false);
});
window.addEventListener("resize", () => { if (!element("session-menu").hidden) positionSessionMenu(); });
window.addEventListener("keydown", (event) => {
  if (event.key !== "Escape" || element<HTMLDialogElement>("unlock-dialog").open) return;
  if (!element("session-menu").hidden) { event.preventDefault(); setSessionMenu(false); }
  else if (root.classList.contains("details-open")) { event.preventDefault(); setDetails(false); }
  else if (!ownsInput() && root.classList.contains("focus-mode")) setFocus(false);
});
function hidePassword() {
  input("password").type = "password";
  text("password-toggle", t.show);
  element("password-toggle").setAttribute("aria-label", t.showPassword);
  element("password-toggle").setAttribute("aria-pressed", "false");
}
element("password-toggle").onclick = () => {
  if (input("password").type === "text") return hidePassword();
  input("password").type = "text";
  text("password-toggle", t.hide);
  element("password-toggle").setAttribute("aria-label", t.hidePassword);
  element("password-toggle").setAttribute("aria-pressed", "true");
};
select("mode").onchange = () => {
  text("mode-description", select("mode").value === "control"
    ? t.controlHint
    : t.observeHint);
};
function showError(error: unknown) {
  const code = error instanceof Error ? error.message : "INTERNAL_ERROR";
  element("error").textContent =
    messages[code] ??
    t.operationFailed(/^[A-Z_]+$/.test(code) ? code : "CONNECTION_ERROR");
  element("error").hidden = false;
}
function check(result: Data): Data {
  if (result.error) {
    const error = typeof result.error === "string"
      ? { code: "CONNECTION_FAILED", reason: result.error } : result.error;
    throw new Error(Object.hasOwn(messages, error.reason)
      ? error.reason : error.code ?? "INTERNAL_ERROR");
  }
  return result;
}
async function devices() {
  const result = await invoke("devices");
  if (!started && result.defaults) {
    input("server").value = result.defaults.server;
    input("port").value = String(result.defaults.port);
  }
  const chosen = select("device").value || context?.device_alias || "";
  select("device").replaceChildren(new Option(t.newDevice, ""));
  savedDevices = result.devices ?? [];
  for (const d of savedDevices)
    select("device").add(
      new Option(d.transport === "lan"
        ? `${d.device_alias} · IP ${d.endpoint}`
        : `${d.device_alias} · ${d.device_id}`, d.device_alias),
    );
  select("device").value = [...select("device").options].some(
    (o) => o.value === chosen,
  )
    ? chosen
    : "";
  deviceChanged();
}
function deviceChanged() {
  const saved = select("device").value;
  const lan = saved ? savedDevices.find(d => d.device_alias === saved)?.transport === "lan"
                    : select("transport").value === "lan";
  element("new-device").hidden = !!saved;
  element("new-device-label").hidden = !!saved;
  element("id-fields").hidden = lan;
  element("lan-fields").hidden = !lan;
  element("server-field").hidden = element("port-field").hidden = lan;
  input("server").disabled = input("port").disabled = !!saved || lan;
  input("password").placeholder = saved ? "" : lan ? t.lanPasswordHint : t.passwordHint;
  text("password-description", [saved && t.savedPasswordHint, lan && t.lanPasswordNote].filter(Boolean).join(" "));
}
select("device").onchange = select("transport").onchange = () => {
  input("password").value = "";
  input("saved-unlock-password").value = "";
  hidePassword();
  deviceChanged();
};
input("save").onchange = () => {
  for (const name of ["remember", "remember-unlock", "authorize"]) {
    input(name).disabled = !input("save").checked;
    if (!input("save").checked) input(name).checked = false;
  }
  savedUnlockChanged();
};
function savedUnlockChanged() {
  element("saved-unlock-field").hidden = !input("remember-unlock").checked;
  if (!input("remember-unlock").checked) input("saved-unlock-password").value = "";
}
input("remember-unlock").onchange = savedUnlockChanged;
function hideUnlockToast() {
  clearTimeout(unlockToastTimer);
  unlockToastTimer = undefined;
  element("unlock-toast").hidden = true;
}
function openUnlockDialog() {
  const dialog = element<HTMLDialogElement>("unlock-dialog");
  if (status.unlock?.state !== "awaiting_password" || dialog.open) return;
  hideUnlockToast();
  dialog.showModal();
}
element("unlock-open").onclick = openUnlockDialog;
element("unlock-close").onclick = () => element<HTMLDialogElement>("unlock-dialog").close();
element<HTMLDialogElement>("unlock-dialog").onclose = () => {
  if (element<HTMLDialogElement>("unlock-dialog").open) return;
  input("unlock-password").value = "";
  input("unlock-remember").checked = false;
};
element("unlock-toast-close").onclick = hideUnlockToast;
function renderUnlock(s: Data) {
  const request = s.unlock;
  const pending = request?.state === "awaiting_password";
  const visible = !!request && ["ready", "waiting_frame"].includes(s.state);
  const sessionChanged = s.session_id !== unlockSessionId;
  const changed = sessionChanged || request?.request_id !== unlockRequestId;
  const stateChanged = changed || request?.state !== unlockState;
  const finished = ["submitted", "verified", "cancelled", "failed"].includes(request?.state);
  const dialog = element<HTMLDialogElement>("unlock-dialog");
  if (changed || !pending || !visible) {
    input("unlock-password").value = "";
    input("unlock-remember").checked = false;
  }
  if (changed || finished) unlockError = "";
  if (changed || !visible) hideUnlockToast();
  if (dialog.open && (changed || !visible || finished)) dialog.close();
  unlockRequestId = request?.request_id;
  unlockSessionId = s.session_id;
  unlockState = request?.state;
  const device = savedDevices.find((d) => d.device_alias === s.device_alias);
  if (request?.credential_saved && device) device.unlock_credential_provider = "keyring";
  const provider = request?.credential_saved ? "keyring" : device?.unlock_credential_provider;
  text("session-unlock-credential", provider === "keyring" ? t.savedUnlock
    : provider === "environment" ? t.environmentUnlock : t.notConfigured);
  element("session-unlock-row").hidden = !visible;
  text("session-unlock-state", unlockStates[request?.state] ?? "—");
  element("session-unlock-state").dataset.state = request?.state ?? "";
  element("unlock-open").hidden = !visible || !pending;
  element("attention").hidden = !visible || !pending;
  element<HTMLButtonElement>("unlock-open").disabled = unlockBusy;
  element("unlock-form").hidden = !pending;
  input("unlock-password").disabled = unlockBusy;
  input("unlock-remember").disabled = unlockBusy || !device;
  element<HTMLButtonElement>("unlock-submit").disabled = unlockBusy;
  element<HTMLButtonElement>("unlock-cancel").disabled = unlockBusy;
  text("unlock-status", unlockError || (unlockBusy || request?.state === "submitting"
    ? t.unlockSubmitting : t.unlockHint));
  if (visible && pending && stateChanged) openUnlockDialog();
  if (visible && finished) {
    text("unlock-toast-title", request.state === "verified" ? t.unlocked : request.state === "submitted" ? t.unlockSubmitted
      : request.state === "cancelled" ? t.unlockCancelled : t.unlockIncomplete);
    let message = ["submitted", "verified"].includes(request.state) ? t.agentContinue : "";
    if (request.credential_saved) message = t.passwordSaved;
    if (request.error) message = messages[request.error.code] ?? t.checkUnlock;
    if (request.persistence_error) message = request.persistence_error === "UNLOCK_NOT_CONFIRMED"
      ? t.confirmUnlock : t.saveFailed;
    text("unlock-toast-message", message);
    element("unlock-toast-message").hidden = !message;
    element("unlock-toast").dataset.state = request.state;
    if (stateChanged && !sessionChanged) {
      element("unlock-toast").hidden = false;
      clearTimeout(unlockToastTimer);
      unlockToastTimer = setTimeout(hideUnlockToast, 6000);
    }
  }
}
element<HTMLFormElement>("unlock-form").onsubmit = async (event) => {
  event.preventDefault();
  if (unlockBusy || !unlockRequestId) return;
  const args: Data = { request_id: unlockRequestId, password: input("unlock-password").value,
    remember_password: input("unlock-remember").checked };
  input("unlock-password").value = "";
  unlockError = "";
  unlockBusy = true;
  renderUnlock(status);
  try {
    const result = await invoke("unlock", args);
    renderStatus({ ...status, unlock: result.unlock });
    await devices();
  } catch (error) {
    unlockError = messages[error instanceof Error ? error.message : ""] ?? t.unlockFailed;
  }
  finally { args.password = undefined; unlockBusy = false; renderUnlock(status); }
};
element("unlock-cancel").onclick = async () => {
  if (!unlockRequestId || unlockBusy) return;
  input("unlock-password").value = "";
  try {
    const result = await invoke("unlock", { request_id: unlockRequestId, cancel: true });
    renderStatus({ ...status, unlock: result.unlock });
  } catch (error) {
    unlockError = messages[error instanceof Error ? error.message : ""] ?? t.cancelFailed;
    renderUnlock(status);
  }
};
function renderStatus(s: Data) {
  const connected = s.state === "ready" || s.state === "waiting_frame";
  const hasSession = connected || s.state === "reconnecting";
  const lost = ["closed", "failed"].includes(s.state);
  if (lost && !disconnectedByUser && ["ready", "waiting_frame"].includes(status.state)) showError(new Error("CONNECTION_LOST"));
  const changedSession = s.session_id !== status.session_id;
  status = s;
  element<HTMLButtonElement>("audio-play").disabled = !connected || usePreview;
  input("audio-volume").disabled = !connected || usePreview;
  const audioLabel = audioPlayer.enabled ? t.mute : t.playAudio;
  text("audio-label", audioLabel);
  element("audio-play").setAttribute("aria-label", audioLabel);
  element("audio-play").setAttribute("aria-pressed", String(audioPlayer.enabled));
  element("audio-play").title = audioLabel;
  if (!connected || changedSession) audioPlayer.flush();
  humanInput.update(connected && ownsInput() ? s.human_input_epoch : undefined);
  humanInput.invertWheel = s.invert_wheel === true;
  invertWheel.hidden = !connected || !ownsInput();
  invertWheel.setAttribute("aria-pressed", String(humanInput.invertWheel));
  text("take-over-label", ownsInput() ? t.returnAgent : t.takeOver);
  element("take-over").setAttribute("aria-pressed", String(ownsInput()));
  element<HTMLButtonElement>("take-over").disabled = !connected || !s.control_allowed ||
    s.viewer_input_protocol !== "events/1" || controlBusy || (!imageAt && !ownsInput());
  element("take-over").hidden = !s.control_allowed || ownsInput();
  element("return-agent").hidden = !connected || !ownsInput();
  element<HTMLButtonElement>("return-agent").disabled = element<HTMLButtonElement>("take-over").disabled;
  renderUnlock(s);
  const connecting = busy || s.state === "waiting_frame" || s.state === "reconnecting";
  root.dataset.session = String(hasSession);
  root.dataset.connected = String(connected);
  root.dataset.connecting = String(connecting);
  root.dataset.controlling = String(connected && s.control === true && s.control_allowed === true && !s.human_paused);
  element("connection").dataset.state = connected ? "online" : connecting ? "connecting" : lost && !disconnectedByUser ? "offline" : "idle";
  text("connection-label", connected ? t.connected : connecting ? t.connecting : lost ? t.disconnected : t.waitingForConnection);
  element("connect-form").hidden = connected || s.state === "reconnecting";
  element("session-card").hidden = !connected && s.state !== "reconnecting";
  text("sidebar-title", hasSession ? t.sessionDetails : t.authorizeAgent);
  text("device-name", hasSession ? s.device_alias || t.remoteComputer : t.remoteScreen);
  if (!hasSession || changedSession) { setDetails(false); setSessionMenu(false, false); }
  // Native control state describes permissions/ownership, not task execution.
  const agentState = s.state === "reconnecting" ? "recovering" : !connected ? "idle"
    : s.control_owner === "human" ? "human" : s.human_paused ? "paused"
    : s.unlock?.state === "awaiting_password" ? "unlock"
    : !s.control_allowed ? "observe" : s.control ? "enabled" : "idle";
  const agentLabel = s.state === "reconnecting" ? t.reconnecting : !connected ? t.waitingForAccess
    : agentState === "human" ? ownsInput() ? t.humanControl : t.otherControl
    : agentState === "paused" ? t.agentPaused : agentState === "unlock" ? t.waitingForUnlock
    : agentState === "observe" ? t.agentObserving : agentState === "enabled" ? t.agentEnabled : t.agentDisabled;
  text("agent-state", agentLabel);
  element("agent-state").dataset.state = agentState;
  const platform = platformName(s.platform);
  const display = `${t.display} ${(s.display ?? 0) + 1}`;
  text("session-info", connected ? `${platform} · ${display}` : t.waitingForDevice);
  text("session-device", s.device_alias || t.remoteComputer);
  text("session-platform", platform);
  const device = savedDevices.find((d) => d.device_alias === s.device_alias);
  const endpoint = s.transport === "lan" ? s.endpoint : undefined;
  element("session-device-id-row").hidden = !endpoint && !device?.device_id;
  const caption = element("session-device-id-row").querySelector("dt");
  if (caption) caption.textContent = endpoint ? t.lanEndpoint : t.deviceId;
  text("session-device-id", endpoint || String(device?.device_id ?? "").replace(/(\d{3})(?=\d)/g, "$1 "));
  element("session-key-row").hidden = !endpoint || !s.peer_fingerprint;
  text("session-key", s.peer_fingerprint ?? "");
  text("session-access", s.control_allowed ? t.viewControl : t.viewOnly);
  text("session-display", display);
  text("session-agent", agentLabel);
  input("recovery").checked = s.reconnect_enabled === true;
  input("recovery").disabled = !s.session_id;
  element("session-agent").dataset.paused = String(!!s.human_paused);
  element<HTMLButtonElement>("pause").disabled = !connected || !s.control_allowed || controlBusy || s.control_owner === "human";
  element("pause").hidden = !connected || !s.control_allowed || s.control_owner === "human";
  element("pause").classList.toggle("soft", !!s.human_paused);
  const pauseLabel = s.human_paused ? t.resumeAgent : t.pauseAgent;
  text("pause-label", pauseLabel);
  element("pause").title = s.human_paused ? t.resumeControl : t.pauseControl;
  element<HTMLButtonElement>("disconnect").disabled = !s.session_id || controlBusy || busy;
  element<HTMLButtonElement>("connect").disabled = busy || connected || !invoke;
  element<HTMLFieldSetElement>("connection-fields").disabled = busy;
  element("connect").setAttribute("aria-busy", String(busy));
  text("connect-label", busy ? `${t.connecting}…` : t.connect);
  if (!connected) {
    element("frame").hidden = true;
    element("empty").hidden = false;
    element("stale").hidden = true;
    resetMetrics();
    if (root.classList.contains("focus-mode")) setFocus(false);
  } else if (changedSession) {
    resetMetrics();
    element("frame").hidden = true;
    element("empty").hidden = false;
  }
  if (!imageAt && !videoFailed && !videoRetryCount) {
    text("empty-title", connected ? t.waitingForFirstFrame : connecting ? t.establishing : lost ? t.ended : t.noDevice);
    text("empty-description", connected ? "" : connecting ? t.waitingForScreen : lost ? t.reconnectHint : t.chooseDevice);
    text("video-state", connecting || connected ? t.waitingForVideo : t.idle);
    element("video-state").dataset.state = "idle";
  }
}
async function connect() {
  if (!invoke || busy || ["ready", "waiting_frame"].includes(status.state)) return;
  element("error").hidden = true;
  disconnectedByUser = false;
  busy = true;
  renderStatus(status);
  const saved = select("device").value;
  let args: Data = {
    mode: select("mode").value,
    display_index: Number(input("display").value),
    save_device: input("save").checked,
    remember_password: input("remember").checked,
    remember_unlock_password: input("remember-unlock").checked,
    persistent_authorization: input("authorize").checked,
    ...(saved
      ? { device_alias: saved }
      : select("transport").value === "lan"
        ? {
            transport: "lan",
            endpoint: input("lan-endpoint").value.trim(),
            ...(input("label").value ? { label: input("label").value } : {}),
          }
        : {
            device_id: input("device-id").value.replace(/\s/g, ""),
            server: input("server").value,
            port: Number(input("port").value),
            ...(input("label").value ? { label: input("label").value } : {}),
          }),
  };
  if (!saved || input("password").value)
    args.password = input("password").value;
  if (input("remember-unlock").checked) args.unlock_password = input("saved-unlock-password").value;
  input("password").value = "";
  input("saved-unlock-password").value = "";
  hidePassword();
  try {
    const result = await invoke("connect", args);
    args = {};
    renderStatus(result);
    if (result.persistence_error)
      showError(new Error(result.persistence_error));
    await devices();
  } catch (error) {
    args = {};
    showError(error);
  } finally {
    busy = false;
    renderStatus(status);
  }
}
element("connect").onclick = () => {
  void connect();
};
element("connect-form").addEventListener("keydown", (event) => {
  if (event.key === "Enter" && event.target instanceof HTMLInputElement) {
    event.preventDefault();
    void connect();
  }
});
input("recovery").onchange = async () => {
  input("recovery").disabled = true;
  try {
    await invoke("recovery", { enabled: input("recovery").checked });
    renderStatus(await invoke("status"));
  } catch (error) { showError(error); renderStatus(status); }
};
element("audio-play").onclick = async () => {
  const enabled = !audioPlayer.enabled;
  element<HTMLButtonElement>("audio-play").disabled = true;
  try {
    await audioPlayer.enable(enabled);
    audioPlayer.volume(Number(input("audio-volume").value));
    await invoke("audio", { enabled });
  } catch (error) { await audioPlayer.enable(false); showError(error); }
  finally { renderStatus(status); }
};
input("audio-volume").oninput = () => audioPlayer.volume(Number(input("audio-volume").value));
invertWheel.onclick = async () => {
  if (!ownsInput() || invertWheel.disabled) return;
  const session_id = status.session_id;
  invertWheel.disabled = true;
  try {
    const result = await invoke("wheel", { session_id, inverted: !humanInput.invertWheel });
    if (session_id === status.session_id) renderStatus({ ...status, invert_wheel: result.invert_wheel });
  } catch (error) { showError(error); }
  finally { invertWheel.disabled = false; }
};
element("take-over").onclick = element("return-agent").onclick = async () => {
  if (controlBusy) return;
  setSessionMenu(false);
  controlBusy = true;
  humanInput.release();
  renderStatus(status);
  try {
    await invoke("control", { operation: ownsInput() ? "resume" : "take_over" });
    renderStatus(await invoke("status"));
  } catch (error) { showError(error); }
  finally { controlBusy = false; renderStatus(status); }
};
element("pause").onclick = async () => {
  if (controlBusy) return;
  controlBusy = true;
  renderStatus(status);
  try {
    await invoke("control", {
      operation: status.human_paused ? "resume" : "pause",
    });
    renderStatus(await invoke("status"));
  } catch (e) {
    showError(e);
  } finally {
    controlBusy = false;
    renderStatus(status);
  }
};
element("disconnect").onclick = async () => {
  if (controlBusy) return;
  setSessionMenu(false);
  controlBusy = true;
  disconnectedByUser = true;
  renderStatus(status);
  try {
    await closePreview();
    await invoke("control", { operation: "disconnect" });
    element("error").hidden = true;
    resetMetrics();
    renderStatus(await invoke("status"));
  } catch (e) {
    disconnectedByUser = false;
    showError(e);
  } finally {
    controlBusy = false;
    renderStatus(status);
  }
};
async function closePreview() {
  audioPlayer.flush();
  ++videoEpoch;
  player?.stop();
  player = undefined;
  videoSession = undefined;
  videoGeneration = undefined;
  videoStarting = videoFailed = false;
  videoRetryCount = videoRetryAt = 0;
  element("video-retry").hidden = true;
  element("video-browser").hidden = true;
  element("panel-status").hidden = true;
}
async function startPreview() {
  if (player || videoStarting || videoFailed || document.hidden ||
      status.state !== "ready" || performance.now() < videoRetryAt) return;
  const epoch = ++videoEpoch;
  videoSession = status.session_id;
  videoGeneration = status.generation;
  videoStarting = true;
  const failed = (error: Error) => {
    if (epoch !== videoEpoch) return;
    if (!CROSSDESK_APPS && error.message === "VIDEO_FIRST_FRAME_TIMEOUT") {
      const delay = firstFrameRetryDelaysMs[videoRetryCount];
      if (delay !== undefined) {
        // The timed-out player has stopped. The next eligible status poll
        // obtains a fresh grant after checking the session and generation.
        player = undefined;
        audioPlayer.flush();
        videoRetryAt = performance.now() + delay;
        ++videoRetryCount;
        element("video-retry").hidden = false;
        text("video-state", t.recoveringVideo);
        element("video-state").dataset.state = "stale";
        text("empty-title", t.recoveringScreen);
        text("empty-description", t.retryFirstFrame(videoRetryCount, firstFrameRetryDelaysMs.length));
        return;
      }
    }
    if (CROSSDESK_APPS && !usePreview &&
        ["VIDEO_POLICY_BLOCKED", "VIDEO_UNAVAILABLE", "VIDEO_FIRST_FRAME_TIMEOUT", "VIDEO_UNSUPPORTED"].includes(error.message)) {
      player?.stop();
      player = undefined;
      usePreview = true;
      videoStarting = false;
      void startPreview();
      return;
    }
    videoFailed = true;
    showError(error);
    element("video-retry").hidden = false;
    element("video-browser").hidden = !CROSSDESK_APPS;
    element("stale").hidden = !imageAt;
    text("video-state", t.videoUnavailable);
    element("video-state").dataset.state = "stale";
    if (!imageAt) {
      text("empty-title", t.noVideo);
      text("empty-description", t.reloadHint);
    }
  };
  const presented = (info: FrameInfo) => {
    if (epoch !== videoEpoch) return;
    if (videoRetryCount) {
      videoRetryCount = videoRetryAt = 0;
      element("video-retry").hidden = true;
    }
    humanInput.setFrame({ ...info, ...(info.sourceSize ?? {}) });
    imageAt = Date.now();
    element("frame").hidden = false;
    element("empty").hidden = true;
    element("stale").hidden = true;
    const size = `${info.width} × ${info.height}`;
    const rate = info.fps > 0 ? `${info.fps.toFixed(1)} FPS` : t.measuring;
    if (size !== frameSize) { frameSize = size; text("resolution", size); }
    if (rate !== frameRate) { frameRate = rate; text("fps", rate); }
    element<HTMLButtonElement>("focus-view").disabled = false;
    text("video-state", usePreview ? t.preview : t.live);
    element("video-state").dataset.state = "live";
  };
  try {
    if (usePreview) {
      audioPlayer.flush();
      element<HTMLButtonElement>("audio-play").disabled = true;
      input("audio-volume").disabled = true;
      element("error").hidden = true;
      text("panel-status", t.previewHint);
      element("panel-status").hidden = false;
      const preview = new PreviewPlayer(element<HTMLCanvasElement>("frame"), status.generation,
        (args) => invoke("preview", args), presented, failed);
      player = preview;
      preview.start();
      return;
    }
    const grant = await invoke("video_open");
    if (epoch !== videoEpoch || document.hidden) return;
    const video = new VideoPlayer(element<HTMLCanvasElement>("frame"), presented,
      failed, element<HTMLCanvasElement>("agent-cursor"), (bytes) => audioPlayer.accept(bytes));
    player = video;
    video.start(grant.url, grant.ticket, grant.protocol, grant.decoder, videoRetryCount);
  } catch (error) {
    failed(error instanceof Error ? error : new Error("VIDEO_UNAVAILABLE"));
  } finally {
    if (epoch === videoEpoch) videoStarting = false;
  }
}
element("video-retry").onclick = async () => {
  await closePreview();
  usePreview = false;
  element("error").hidden = true;
  await startPreview();
};
element("video-browser").onclick = async () => {
  try {
    const result = await app!.callServerTool({name: "crossdesk_open_browser", arguments: {view_id: context!.view_id}});
    if (result.isError) throw new Error("VIDEO_UNAVAILABLE");
    started = false;
    await closePreview();
    element("error").hidden = true;
    for (const name of ["connect", "pause", "disconnect"])
      element<HTMLButtonElement>(name).disabled = true;
    element("panel-status").hidden = false;
    element("panel-status").textContent = t.browserOpened;
  } catch (error) { showError(error); }
};
async function poll() {
  if (polling || !invoke || !started || document.hidden || busy || controlBusy) return;
  polling = true;
  try {
    const epoch = videoEpoch;
    const next = await invoke("status");
    if (epoch !== videoEpoch) return;
    renderStatus(next);
    if (videoSession && (videoSession !== status.session_id ||
        videoGeneration !== status.generation)) {
      if (videoFailed) element("error").hidden = true;
      await closePreview();
    }
    if (status.state !== "ready" || document.hidden) {
      await closePreview();
      return;
    }
    await startPreview();
    const stale = !!imageAt && Date.now() - imageAt > 2000;
    element("stale").hidden = !stale;
    if (stale) {
      if (!videoRetryCount && !videoFailed) text("video-state", t.waitingForVideo);
      element("video-state").dataset.state = "stale";
      text("fps", "—");
      frameRate = "";
    }
  } catch (error) { showError(error); }
  finally { polling = false; }
}
document.addEventListener("visibilitychange", () => {
  if (document.hidden) void closePreview();
  else void poll();
});
window.addEventListener("pagehide", () => {
  element<HTMLDialogElement>("unlock-dialog").close();
  hideUnlockToast();
  input("unlock-password").value = "";
  input("saved-unlock-password").value = "";
  void closePreview();
});
setInterval(() => {
  void poll();
}, 1000);
async function ready(next: Data) {
  if (
    started &&
    context?.view_id === next.view_id &&
    context?.view_generation === next.view_generation
  )
    return;
  if (started) await closePreview();
  context = next;
  element("panel-status").hidden = true;
  started = false;
  await invoke("ready");
  await devices();
  started = true;
  element<HTMLButtonElement>("connect").disabled = false;
  await poll();
}
async function start() {
  if (CROSSDESK_APPS) {
    const { App } = await import("@modelcontextprotocol/ext-apps");
    app = new App({ name: "CrossDesk MCP", version: CROSSDESK_MCP_VERSION }, {});
    const names: Record<string, string> = {
      ready: "crossdesk_ui_ready",
      devices: "crossdesk_ui_list_devices",
      status: "crossdesk_ui_get_session",
      connect: "crossdesk_ui_connect",
      video_open: "crossdesk_video_open",
      preview: "crossdesk_ui_preview",
      control: "crossdesk_viewer_control",
      unlock: "crossdesk_ui_unlock",
      recovery: "crossdesk_ui_recovery",
      input: "crossdesk_ui_input",
      wheel: "crossdesk_ui_wheel",
      audio: "crossdesk_ui_audio",
    };
    let connected = false,
      initial: Data | undefined;
    invoke = async (name, args = {}) => {
      const result = await app!.callServerTool({
        name: names[name]!,
        arguments: {
          ...args,
          view_id: context!.view_id,
          view_generation: context!.view_generation,
          ui_token: context!.ui_token,
        },
      });
      const data =
        result.structuredContent ??
        JSON.parse((result.content?.[0] as Data)?.text ?? "{}");
      check(data);
      return name === "preview" ? (result._meta?.["crossdesk/preview"] as Data) ?? data : data;
    };
    app.ontoolresult = (result) => {
      const meta = result._meta?.["crossdesk/ui"] as Data | undefined;
      if (!meta) return;
      initial = { ...(result.structuredContent ?? {}), ...meta };
      if (connected) void ready(initial).catch(showError);
    };
    app.onteardown = async () => {
      await closePreview();
      return {};
    };
    await app.connect();
    connected = true;
    if (initial) await ready(initial);
  } else {
    let csrf = "";
    const request = async (path: string, body?: Data) =>
      check(
        await (
          await fetch("/api/" + path, {
            method: body ? "POST" : "GET",
            credentials: "same-origin",
            headers: body
              ? { "Content-Type": "application/json", "X-CrossDesk-CSRF": csrf }
              : {},
            body: body ? JSON.stringify(body) : undefined,
            cache: "no-store",
          })
        ).json(),
      );
    const bootstrap = new URLSearchParams(location.hash.slice(1)).get(
      "bootstrap",
    );
    history.replaceState(null, "", location.pathname);
    const result = bootstrap
      ? await request("bootstrap", { token: bootstrap })
      : await request("context");
    csrf = result.csrf;
    invoke = (name, args = {}) =>
      request(name, { ...args, view_id: context!.view_id });
    const previous = sessionStorage.getItem("crossdesk-view");
    const selected = bootstrap ? result : result.views.find((view: Data) => view.view_id === previous) ?? result.views.at(-1);
    await ready(selected);
    sessionStorage.setItem("crossdesk-view", selected.view_id);
  }
}
void start().catch(showError);
