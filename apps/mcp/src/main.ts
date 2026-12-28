#!/usr/bin/env node
import { VERSION } from "./version.js";
import type { DeviceStore, Device } from "./store.js";

async function setup(store: DeviceStore, view?: string) {
  const { createInterface } = await import("node:readline/promises");
  const { Writable } = await import("node:stream");
  const { pairBrowser, openURL } = await import("./browser.js");
  const { localText: t, prompt } = await import("./local-text.js");
  const { Failure, parse, uiConnect, unlockPassword } = await import("./common.js");
  if (!process.stdin.isTTY || !process.stdout.isTTY)
    throw new Failure("SETUP_REQUIRES_TERMINAL");
  if (view) {
    const url = await pairBrowser(store.directory, view);
    if (!url) throw new Failure("PANEL_NOT_FOUND");
    if (await openURL(url)) process.stdout.write(`${t.pairingOpened}\n`);
    else process.stdout.write(`${t.pairingLink}\n${url}\n`);
    return;
  }
  let hidden = false;
  const output = new Writable({
    write(chunk, _encoding, done) {
      if (!hidden) process.stdout.write(chunk);
      done();
    },
  });
  const rl = createInterface({
    input: process.stdin,
    output,
    terminal: true,
    historySize: 0,
  });
  const question = async (label: string, preset?: string | number) =>
    (await rl.question(prompt(label, preset))).trim();
  try {
    const config = await store.config();
    process.stdout.write(`CrossDesk MCP · ${t.setup}\n${t.storage}\n`);
    const name = await question(t.alias);
    const previous = config.devices.find((d) => d.alias === name);
    if (previous?.transport === "lan") throw new Failure("DEVICE_ALIAS_CONFLICT");
    const device = previous?.device_id ?? (await question(t.deviceId));
    const server =
      previous?.server ??
      ((await question(t.server, config.server)) || config.server);
    const port =
      previous?.port ??
      Number((await question(t.port, config.port)) || config.port);
    const permission = await question(t.autoConnect);
    const environment = await question(t.passwordVariable);
    let password: string | undefined;
    if (!environment) {
      hidden = true;
      process.stdout.write(prompt(t.accessPassword));
      try {
        password = await rl.question("");
      } finally {
        hidden = false;
        process.stdout.write("\n");
      }
    }
    parse(uiConnect, {
      transport: "id",
      device_id: device,
      label: name,
      server,
      port,
      password,
    });
    const d: Device = {
      alias: name,
      transport: "id",
      device_id: device,
      server,
      port,
      ...(permission === "observe" || permission === "control"
        ? { authorization: permission }
        : {}),
      ...(environment
        ? { credential: "environment", environment_variable: environment }
        : {}),
      ...(previous?.unlock_credential ? {
        unlock_credential: previous.unlock_credential,
        unlock_environment_variable: previous.unlock_environment_variable,
      } : {}),
    };
    let unlockSecret: string | undefined;
    if ((await question(t.setupUnlock)).toLowerCase() === "y") {
      const variable = await question(t.unlockVariable);
      if (variable) {
        d.unlock_credential = "environment";
        d.unlock_environment_variable = variable;
      } else {
        hidden = true;
        process.stdout.write(prompt(t.lockPassword));
        try { unlockSecret = parse(unlockPassword, await rl.question("")); }
        finally { hidden = false; process.stdout.write("\n"); }
      }
    }
    await store.save(d, password, unlockSecret);
    password = undefined;
    unlockSecret = undefined;
    process.stdout.write(`${t.saved}\n`);
  } finally {
    hidden = false;
    rl.close();
  }
}

const commands = ["serve", "view", "setup", "doctor"];
const usage = `crossdesk-mcp doctor [--json] [--stdio] [--config-dir directory]
  Check this installation without connecting to a device. Add --stdio to verify initialize and tools/list.
crossdesk-mcp serve --stdio [--panel auto|apps|browser|terminal|off] [--browser-launch auto|host|system] [--video-path browser|minirtc] [--video-decoder auto|software] [--config-dir directory]
Defaults: --panel=auto --browser-launch=auto (Codex/DeepSeek Harness: host sidebar browser; other clients: local environment/system browser)
Explicit host sidebar: --panel=browser --browser-launch=host
System browser: --panel=browser --browser-launch=system
crossdesk-mcp view --view VIEW_ID [--config-dir directory] [--cell-aspect 0.5]
crossdesk-mcp setup [--config-dir directory]
crossdesk-mcp setup --open-panel --view VIEW_ID [--config-dir directory]
Development: doctor and serve accept --native-binary /absolute/path/to/crossdesk-cli
Options: --help, --version, --verbose (internal error details)
`;

function fail(message: string) {
  process.stderr.write(`crossdesk-mcp: ${message}\n`);
  process.exitCode = 1;
}

function internalError(error: unknown) {
  if (!process.argv.includes("--verbose")) {
    fail("INTERNAL_ERROR. Run again with --verbose for diagnostic details.");
    return;
  }
  // Error messages, command arguments and child output can contain credentials.
  const frames = error instanceof Error ? error.stack?.split("\n")
    .filter(line => /^\s+at /.test(line)).slice(0, 6) : [];
  fail(`INTERNAL_ERROR (Node ${process.versions.node}, MCP ${VERSION})\n${frames?.join("\n") ?? ""}`);
}

async function main() {
  // Check before loading SDK modules, which may require newer Node APIs.
  if (Number(process.versions.node.split(".")[0]) < 22) {
    const fix = `Node.js 22 or newer is required (found ${process.versions.node}). Upgrade Node.js and update the MCP host's Node path.`;
    if (process.argv.includes("doctor") && process.argv.includes("--json")) {
      process.stdout.write(JSON.stringify({ ok: false, code: "NODE_VERSION_UNSUPPORTED",
        node_version: process.versions.node, mcp_version: VERSION, fix }) + "\n");
      process.exitCode = 1;
    } else fail(`NODE_VERSION_UNSUPPORTED. ${fix}`);
    return;
  }
  const { parseArgs } = await import("node:util");
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    strict: true,
    options: {
      stdio: { type: "boolean" },
      json: { type: "boolean" },
      verbose: { type: "boolean" },
      panel: { type: "string" },
      "browser-launch": { type: "string" },
      "video-path": { type: "string" },
      "video-decoder": { type: "string" },
      "config-dir": { type: "string" },
      "native-binary": { type: "string" },
      "open-panel": { type: "boolean" },
      view: { type: "string" },
      "cell-aspect": { type: "string" },
      help: { type: "boolean" },
      version: { type: "boolean" },
    },
  });
  if (values.version) {
    process.stdout.write(`${VERSION}\n`);
    return;
  }
  if (values.help || !positionals.length) {
    process.stdout.write(usage);
    return;
  }
  const command = positionals[0]!;
  if (positionals.length !== 1 || !commands.includes(command)) {
    const description = commands.includes(command) ? "Unexpected positional arguments"
      : `Unknown command ${JSON.stringify(command.slice(0, 80))}`;
    return fail(`INVALID_COMMAND. ${description}. Available commands: ${commands.join(", ")}. Run crossdesk-mcp --help.`);
  }
  if (values.json && command !== "doctor")
    return fail("INVALID_ARGUMENT. --json is only supported by crossdesk-mcp doctor.");
  if (command === "doctor") {
    const unsupported = Object.keys(values).find(
      (key) => !["json", "stdio", "verbose", "native-binary", "config-dir"].includes(key),
    );
    if (unsupported)
      return fail(`INVALID_ARGUMENT. doctor does not support --${unsupported}. Run crossdesk-mcp --help.`);
  }
  if (values["native-binary"] === "" || values["config-dir"] === "")
    return fail("INVALID_ARGUMENT. --native-binary and --config-dir require non-empty paths.");
  if (command === "serve" && !values.stdio)
    return fail("STDIO_REQUIRED. Run crossdesk-mcp serve --stdio.");
  const { DeviceStore } = await import("./store.js");
  const { Failure } = await import("./common.js");
  const { configFix, keyringFix, doctor } = await import("./doctor.js");
  const store = new DeviceStore(values["config-dir"] || process.env.CROSSDESK_MCP_CONFIG_DIR || undefined);
  const override = values["native-binary"] ?? process.env.CROSSDESK_NATIVE_BINARY;
  try {
    if (command === "doctor")
      return await doctor(store, override, values);
    if (command === "serve")
      return await serve(store, override, values);
    await store.initialize();
    if (command === "view") {
      if (!values.view) throw new Failure("VIEW_REQUIRED");
      const { terminalView } = await import("./terminal-view.js");
      return await terminalView(store.directory, values.view, Number(values["cell-aspect"] ?? 0.5));
    }
    if (values["open-panel"] && !values.view) throw new Failure("VIEW_REQUIRED");
    await setup(store, values["open-panel"] ? values.view : undefined);
  } catch (error) {
    if (!(error instanceof Failure)) throw error;
    const hints: Record<string, string> = {
      CONFIG_DIR_NOT_WRITABLE: `${store.directory}. ${configFix}`,
      CONFIG_INVALID: `Check ${store.file} or choose another --config-dir.`,
      CREDENTIAL_STORE_UNAVAILABLE: keyringFix,
      INVALID_ARGUMENT: "Check option values with crossdesk-mcp --help.",
      VIEW_REQUIRED: "Supply --view VIEW_ID.",
    };
    const hint = hints[error.code] ?? error.reason;
    fail(`${error.message}${hint ? `. ${hint}` : ""}`);
  }
}

async function serve(
  store: DeviceStore,
  override: string | undefined,
  values: Record<string, string | boolean | undefined>,
) {
  const { panel, browserLaunch, parse, Failure, videoOptions } = await import("./common.js");
  const { nativeBinary } = await import("./native.js");
  const binary = await nativeBinary(override);
  await store.initialize();
  const config = await store.config();
  const policy = parse(panel, values.panel ?? config.panel);
  const launch = parse(browserLaunch, values["browser-launch"] ?? "auto");
  // Other explicit panel policies do not use the browser launch default.
  // auto resolves per client when a browser panel is opened.
  if (values["browser-launch"] === "host" && !["auto", "browser"].includes(policy))
    throw new Failure("BROWSER_LAUNCH_REQUIRES_BROWSER");
  const { serveStdio, StdioServerTransport } = await import("@modelcontextprotocol/server/stdio");
  const { Sessions } = await import("./sessions.js");
  const { BrowserPanel } = await import("./browser.js");
  const { TerminalPanel } = await import("./terminal.js");
  const { createServer } = await import("./server.js");
  const sessions = new Sessions(
    store,
    policy,
    binary,
    parse(videoOptions, {
      decode_path: values["video-path"] ?? config.video.decode_path,
      decoder: values["video-decoder"] ?? config.video.decoder,
    }),
  );
  const browser = new BrowserPanel(sessions, launch);
  const terminal = new TerminalPanel(sessions);
  const handle = serveStdio(() => createServer(sessions, browser, terminal), {
    transport: new StdioServerTransport(),
    onerror: () => process.stderr.write("crossdesk-mcp: protocol error\n"),
  });
  let closing = false;
  const close = async () => {
    if (closing) return;
    closing = true;
    await terminal.close();
    await browser.close();
    await sessions.close();
    await handle.close();
  };
  process.stdin.once("end", () => {
    void close();
  });
  for (const signal of ["SIGINT", "SIGTERM", "SIGHUP"] as const)
    process.once(signal, () => {
      void close().finally(() => {
        process.exitCode = 0;
      });
    });
  process.once("uncaughtException", (error) => {
    internalError(error);
    void close().finally(() => {
      process.exitCode = 1;
    });
  });
}
main().catch((error) => {
  if (error instanceof TypeError && "code" in error && String(error.code).startsWith("ERR_PARSE_ARGS_")) {
    const option = error.message.match(/'(--?[\w-]+)/)?.[1];
    const reason = error.code === "ERR_PARSE_ARGS_UNKNOWN_OPTION" ? "Unknown option" : "Invalid option value";
    fail(`INVALID_ARGUMENT. ${reason}${option ? ` ${option}` : ""}. Run crossdesk-mcp --help.`);
  } else internalError(error);
});
