const vscode = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");
const { exeName, executable, findInPath, installed } = require("./resolve-server");

let client;

async function startServer() {
  if (!vscode.workspace.isTrusted || client) return;
  const config = vscode.workspace.getConfiguration("thorne");
  // Never pick an executable supplied by the workspace being opened.
  const custom = config.inspect("serverPath")?.globalValue;
  let command = custom
    ? (executable(custom) ? custom : undefined)
    : (executable(installed) ? installed : findInPath(exeName, process.env.PATH));
  if (!command) {
    const action = "Locate " + exeName;
    const detail = custom ? "Check the machine setting thorne.serverPath." : "Check the installation or PATH.";
    if (await vscode.window.showErrorMessage("Thorne: cannot find " + exeName + ". " + detail, action) !== action) return;
    const [uri] = await vscode.window.showOpenDialog({canSelectMany: false, openLabel: action}) || [];
    if (!uri) return;
    if (!executable(uri.fsPath)) {
      await vscode.window.showErrorMessage("Thorne: the selected file is not an executable.");
      return;
    }
    command = uri.fsPath;
    await config.update("serverPath", command, vscode.ConfigurationTarget.Global);
  }

  client = new LanguageClient(
    "thorneLsp", "Thorne Language Server",
    { command, args: ["--lsp"], transport: TransportKind.stdio },
    { documentSelector: [{ scheme: "file", language: "thorne" }] }
  );
  try {
    await client.start();
  } catch (error) {
    client = undefined;
    throw error;
  }
}

async function activate(context) {
  context.subscriptions.push(vscode.workspace.onDidGrantWorkspaceTrust(startServer));
  await startServer();
}

function deactivate() {
  return client?.stop();
}

module.exports = { activate, deactivate };
