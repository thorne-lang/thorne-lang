const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const manifest = require("../package.json");

test("compiler selection belongs to the machine, not the opened project", () => {
  assert.equal(manifest.contributes.configuration.properties["thorne.serverPath"].scope, "machine");
  assert.notEqual(manifest.capabilities.untrustedWorkspaces.supported, true);
});

test("PATH lookup accepts an installed compiler and ignores relative entries", (t) => {
  const { findInPath, executable } = require("../resolve-server.js");
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "thorne-path-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const name = process.platform === "win32" ? "thc.exe" : "thc";
  const file = path.join(dir, name);
  fs.writeFileSync(file, "", { mode: 0o700 });
  assert.equal(findInPath(name, ["", ".", dir].join(path.delimiter)), file);
  assert.equal(findInPath(name, "."), undefined);
  assert.equal(executable(dir), false);
});
