import { mkdir, mkdtemp, rm, unlink, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { token } from "./common.js";
import { inspectNative, nativeProblem } from "./native.js";
import type { DeviceStore } from "./store.js";
import { VERSION } from "./version.js";

export const configFix = "Choose a writable private directory with --config-dir or CROSSDESK_MCP_CONFIG_DIR.";
export const keyringFix = "Enable npm optional dependencies and unlock the system credential store. You can also use environment variables in crossdesk-mcp setup or enter passwords in the panel without saving them.";

async function checkConfig(store: DeviceStore) {
  const directory = store.directory;
  try {
    // Unlike server initialization, a diagnostic must not chmod an existing directory.
    await mkdir(directory, { recursive: true, mode: 0o700 });
    const probe = `.doctor-${token()}`;
    for (const path of [directory, join(directory, "logs")]) {
      const file = join(path, probe);
      try {
        await writeFile(file, "", { flag: "wx", mode: 0o600 });
      } catch (error) {
        // The service creates logs/ on first start.
        if (path !== directory && (error as NodeJS.ErrnoException).code === "ENOENT") continue;
        throw error;
      }
      await unlink(file);
    }
  } catch {
    return { ok: false, directory, writable: false, code: "CONFIG_DIR_NOT_WRITABLE", fix: configFix };
  }
  try {
    await store.config();
    return { ok: true, directory, writable: true };
  } catch {
    return { ok: false, directory, writable: true, code: "CONFIG_INVALID", fix: "Check devices.json or select a different --config-dir." };
  }
}

async function checkStdio(directory: string, override?: string) {
  const { Client } = await import("@modelcontextprotocol/client");
  const { StdioClientTransport } = await import("@modelcontextprotocol/client/stdio");
  const client = new Client({ name: "crossdesk-mcp-doctor", version: VERSION });
  // Use a fresh profile so the child cannot change permissions or access saved devices.
  const profile = await mkdtemp(join(directory, ".doctor-"));
  try {
    const transport = new StdioClientTransport({
      command: process.execPath,
      args: [fileURLToPath(new URL("./main.js", import.meta.url)), "serve", "--stdio",
        "--config-dir", profile, ...(override ? ["--native-binary", override] : [])],
      stderr: "ignore",
    });
    await client.connect(transport, { timeout: 15000 });
    const { tools } = await client.listTools({}, { timeout: 5000 });
    const server = client.getServerVersion();
    if (server?.name !== "crossdesk-mcp" || server.version !== VERSION ||
        !tools.some((tool) => tool.name === "crossdesk_open"))
      throw new Error("Unexpected MCP server or tool list");
    return { ok: true as const, tools: tools.length };
  } finally {
    await client.close().finally(() => rm(profile, { recursive: true, force: true }));
  }
}

export async function doctor(
  store: DeviceStore,
  override: string | undefined,
  { json, stdio }: { json?: boolean; stdio?: boolean },
) {
  const [config, native, keyring] = await Promise.all([
    checkConfig(store),
    inspectNative(override),
    store.checkKeyring().then(() => ({ ok: true as const }), () => ({
      ok: false as const, code: "CREDENTIAL_STORE_UNAVAILABLE", fix: keyringFix,
    })),
  ]);
  const probe = stdio && config.ok && native.ok
    ? await checkStdio(store.directory, override).catch(() => ({
        ok: false as const, code: "STDIO_CHECK_FAILED", fix: "Check serve --stdio startup and reinstall the MCP package.",
      }))
    : undefined;
  const ok = config.ok && native.ok && (probe?.ok ?? true);
  if (json) {
    process.stdout.write(JSON.stringify({
      ok, node_version: process.versions.node, mcp_version: VERSION,
      config, native, keyring, stdio: probe,
    }) + "\n");
  } else {
    const lines = [
      `[OK] Node.js ${process.versions.node} (${native.platform})`,
      `[OK] CrossDesk MCP ${VERSION}`,
      config.ok ? `[OK] Writable configuration: ${config.directory}`
        : `[FAIL] ${config.code}: ${config.directory}\n${config.fix}`,
    ];
    if (native.source === "override")
      lines.push("[SKIP] Native package (explicit executable)");
    else if (native.package_installed && native.package_version === native.expected_version)
      lines.push(`[OK] ${native.package_name}@${native.package_version} (${native.source})`);
    if (native.ok) {
      lines.push(`[OK] crossdesk-cli ${native.native_version ?? "(version not reported)"}: ${native.binary}`,
        `[OK] automation_protocol: ${native.doctor.automation_protocol}`);
    } else {
      lines.push(`[FAIL] ${nativeProblem(native)}`);
    }
    lines.push(keyring.ok ? "[OK] System credential store" : `[WARN] ${keyring.code}. ${keyring.fix}`);
    if (probe) lines.push(probe.ok ? `[OK] stdio initialize, tools/list (${probe.tools} tools)`
      : `[FAIL] ${probe.code}. ${probe.fix}`);
    process.stdout.write(lines.join("\n") + "\n");
  }
  if (!ok) process.exitCode = 1;
}
