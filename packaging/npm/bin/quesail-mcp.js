#!/usr/bin/env node
"use strict";

const { spawn } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

const CLI_SUBCOMMANDS = new Set([
  "mcp",
  "serve",
  "config",
  "doctor",
  "capabilities",
  "context",
  "connections",
  "server-info",
  "catalog",
  "schemas",
  "objects",
  "describe",
  "ddl",
  "dependencies",
  "search",
  "explain",
  "sample",
  "select",
  "query",
  "execute",
  "command-read",
  "command-execute",
  "ask",
  "open",
  "open-sql",
  "agent",
]);

const OPTIONS_WITH_VALUE = new Set([
  "--endpoint",
  "--model",
  "--api",
  "--profile",
  "--provider",
  "--executable",
  "--file",
  "--dialect",
  "--port",
  "--transport",
  "--format",
  "--data-dir",
  "--connection",
  "--database",
  "--schema",
  "--filter",
  "--columns",
  "--object",
  "--limit",
  "--skills-dir",
  "--kind",
  "--text",
  "--scope",
  "--node-kind",
  "--node-name",
]);

function isExecutableFile(filePath) {
  if (!filePath) return false;
  try {
    const stat = fs.statSync(filePath);
    if (!stat.isFile()) return false;
    if (process.platform === "win32") return true;
    fs.accessSync(filePath, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function findInPath(binaryName) {
  const envPath = process.env.PATH || "";
  const separator = process.platform === "win32" ? ";" : ":";
  for (const dir of envPath.split(separator)) {
    if (!dir) continue;
    const candidate = path.join(dir, binaryName);
    if (isExecutableFile(candidate)) return candidate;
  }
  return null;
}

function candidateBinaryPaths() {
  const exeName = process.platform === "win32" ? "quesail-cli.exe" : "quesail-cli";
  const packageRoot = path.resolve(__dirname, "..");
  const candidates = [];

  if (process.env.QUESAIL_CLI_PATH) {
    candidates.push(process.env.QUESAIL_CLI_PATH);
  }

  candidates.push(
    path.join(packageRoot, "vendor", `${process.platform}-${process.arch}`, exeName),
    path.join(packageRoot, "vendor", exeName),
    path.join(packageRoot, "bin", exeName)
  );

  const onPath = findInPath(exeName);
  if (onPath) candidates.push(onPath);

  if (process.platform === "darwin") {
    candidates.push(
      "/Applications/Quesail.app/Contents/MacOS/quesail-cli",
      path.join(os.homedir(), "Applications/Quesail.app/Contents/MacOS/quesail-cli"),
      "/opt/homebrew/bin/quesail-cli",
      "/usr/local/bin/quesail-cli"
    );
  } else if (process.platform === "win32") {
    const localAppData = process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local");
    const programFiles = process.env.ProgramFiles || "C:\\Program Files";
    candidates.push(
      path.join(localAppData, "Programs", "Quesail", "application", "quesail-cli.exe"),
      path.join(programFiles, "Quesail", "quesail-cli.exe"),
      path.join(os.homedir(), "scoop", "apps", "quesail", "current", "quesail-cli.exe")
    );
  } else {
    candidates.push(
      "/usr/local/bin/quesail-cli",
      "/usr/bin/quesail-cli",
      "/app/bin/quesail-cli"
    );
  }

  return candidates;
}

function resolveQuesailCli() {
  for (const candidate of candidateBinaryPaths()) {
    if (isExecutableFile(candidate)) return candidate;
  }
  return null;
}

function buildCliArgs(argv) {
  let hasSubcommand = false;
  let hasMetaFlag = false;

  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--help" || arg === "-h" || arg === "--version" || arg === "-v") {
      hasMetaFlag = true;
      continue;
    }
    if (arg.startsWith("-")) {
      const flagName = arg.includes("=") ? arg.slice(0, arg.indexOf("=")) : arg;
      if (!arg.includes("=") && OPTIONS_WITH_VALUE.has(flagName)) {
        i += 1;
      }
      continue;
    }
    if (CLI_SUBCOMMANDS.has(arg)) {
      hasSubcommand = true;
    }
    break;
  }

  if (hasSubcommand || hasMetaFlag) {
    return argv;
  }
  return ["mcp", ...argv];
}

function main() {
  const cliBinary = resolveQuesailCli();
  if (!cliBinary) {
    process.stderr.write(
      [
        "Error: Unable to locate the Quesail CLI executable (quesail-cli).",
        "Install Quesail (Homebrew: `brew install --cask quesail` or `brew install quesail-cli`,",
        "Scoop: `scoop install quesail`, Winget: `winget install Quesail.Quesail`),",
        "or set QUESAIL_CLI_PATH to the full path of quesail-cli.",
        "",
      ].join("\n")
    );
    process.exit(127);
  }

  const cliArgs = buildCliArgs(process.argv.slice(2));
  const child = spawn(cliBinary, cliArgs, {
    stdio: "inherit",
    windowsHide: true,
  });

  const forwardSignal = (signal) => {
    if (!child.killed) {
      child.kill(signal);
    }
  };

  process.on("SIGINT", () => forwardSignal("SIGINT"));
  process.on("SIGTERM", () => forwardSignal("SIGTERM"));

  child.on("error", (err) => {
    process.stderr.write(`Error starting quesail-cli (${cliBinary}): ${err.message}\n`);
    process.exit(1);
  });

  child.on("exit", (code, signal) => {
    if (signal) {
      process.kill(process.pid, signal);
      return;
    }
    process.exit(code === null ? 1 : code);
  });
}

main();
