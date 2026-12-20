const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

const isWindows = process.platform === "win32";
const exeName = isWindows ? "thc.exe" : "thc";
const installed = path.join(
  isWindows ? (process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local")) : os.homedir(),
  isWindows ? "Thorne" : ".thorne", "bin", exeName
);

function executable(candidate) {
  if (!candidate || !path.isAbsolute(candidate)) return false;
  try {
    if (!fs.statSync(candidate).isFile()) return false;
    if (isWindows) return path.extname(candidate).toLowerCase() === ".exe";
    fs.accessSync(candidate, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function findInPath(name, envPath) {
  for (const dir of (envPath || "").split(path.delimiter)) {
    if (!path.isAbsolute(dir)) continue;
    const candidate = path.join(dir, name);
    if (executable(candidate)) return candidate;
  }
  return undefined;
}

module.exports = { exeName, executable, findInPath, installed };
