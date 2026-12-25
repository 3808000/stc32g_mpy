// Mock VS Code API + real bridge integration test for the extension.
const Module = require('module');
const path = require('path');

if (!process.env.STC_MPY_TEST_PIPE_CMD && !process.env.TEST_PORT) {
  throw new Error('Set STC_MPY_TEST_PIPE_CMD to a host simulator before running this test.');
}

const state = {
  commands: new Map(),
  context: new Map(),
  providers: new Map(),
  treeView: null,
  status: null,
  terminals: [],
  messages: [],
  configValues: {
    port: process.env.TEST_PORT || 'COM8',
    pythonPath: process.env.TEST_PYTHON || '',
    baudrate: 115200,
    autoConnect: false,
    softResetOnConnect: false,
    uploadPathMode: 'workspaceRelative',
    autoCreateDirectories: true,
    verifyUpload: true,
    safeUpload: true,
    chunkSize: 512,
    runTimeoutSeconds: 10,
  },
};

class EventEmitter {
  constructor() {
    this.listeners = new Set();
    this.event = (cb) => {
      this.listeners.add(cb);
      return { dispose: () => this.listeners.delete(cb) };
    };
  }
  fire(value) { for (const cb of [...this.listeners]) cb(value); }
  dispose() { this.listeners.clear(); }
}

class Uri {
  constructor(scheme, uriPath) { this.scheme = scheme; this.path = uriPath; this.fsPath = uriPath; }
  static from(o) { return new Uri(o.scheme, o.path); }
  static file(p) { return new Uri('file', p); }
  static joinPath(base, ...segs) { return new Uri(base.scheme, path.posix.join(base.path || '', ...segs)); }
  toString() { return `${this.scheme}:${this.path}`; }
}

class Disposable {
  constructor(fn) { this._fn = fn; }
  dispose() { if (this._fn) this._fn(); }
}
class TreeItem {
  constructor(label, collapsibleState) { this.label = label; this.collapsibleState = collapsibleState; }
}
class ThemeIcon { constructor(id) { this.id = id; } }
class FileSystemError extends Error {
  constructor(message, code) { super(message); this.code = code; }
  static FileNotFound(m) { return new FileSystemError(m, 'FileNotFound'); }
  static FileExists(m) { return new FileSystemError(m, 'FileExists'); }
  static FileNotADirectory(m) { return new FileSystemError(m, 'FileNotADirectory'); }
  static FileIsADirectory(m) { return new FileSystemError(m, 'FileIsADirectory'); }
  static NoPermissions(m) { return new FileSystemError(m, 'NoPermissions'); }
  static Unavailable(m) { return new FileSystemError(m, 'Unavailable'); }
}

const vscode = {
  EventEmitter, Uri, Disposable, TreeItem, ThemeIcon, FileSystemError,
  FileType: { Unknown: 0, File: 1, Directory: 2, SymbolicLink: 64 },
  FileChangeType: { Changed: 1, Created: 2, Deleted: 3 },
  ProgressLocation: { Notification: 15 },
  StatusBarAlignment: { Left: 1, Right: 2 },
  TreeItemCollapsibleState: { None: 0, Collapsed: 1, Expanded: 2 },
  workspace: {
    workspaceFolders: [],
    getWorkspaceFolder() { return undefined; },
    getConfiguration(section) {
      return {
        get(key, def) {
          if (section === 'stcMpy') {
            if (Object.prototype.hasOwnProperty.call(state.configValues, key)) {
              return state.configValues[key];
            }
            return def;
          }
          return def;
        },
        async update() {},
      };
    },
    registerFileSystemProvider(scheme, provider) {
      state.providers.set(scheme, provider);
      return new Disposable(() => state.providers.delete(scheme));
    },
    fs: {},
  },
  window: {
    activeTextEditor: undefined,
    createOutputChannel() {
      return { append() {}, appendLine(s) { if (process.env.TEST_VERBOSE) console.log('[output]', s); }, show() {}, dispose() {} };
    },
    createTreeView(viewId, options) {
      state.treeView = Object.assign({ viewId, message: undefined, description: undefined, dispose() {} }, options);
      return state.treeView;
    },
    createStatusBarItem() {
      state.status = { show() {}, dispose() {} };
      return state.status;
    },
    createTerminal(options) {
      const term = {
        name: options.name,
        pty: options.pty,
        shown: false,
        show() { this.shown = true; if (this.pty) setImmediate(() => this.pty.open()); },
        dispose() { if (this.pty) this.pty.close(); },
      };
      state.terminals.push(term);
      return term;
    },
    async withProgress(options, task) {
      return await task({ report() {} });
    },
    showErrorMessage(msg) { state.messages.push(['error', msg]); console.log('[error]', msg); return Promise.resolve(undefined); },
    showWarningMessage(msg) { state.messages.push(['warning', msg]); console.log('[warning]', msg); return Promise.resolve(undefined); },
    showInformationMessage(msg) { state.messages.push(['info', msg]); console.log('[info]', msg); return Promise.resolve(undefined); },
    showQuickPick(items) { return Promise.resolve(items[0]); },
    showInputBox() { return Promise.resolve(undefined); },
    showTextDocument() { return Promise.resolve(undefined); },
    showSaveDialog() { return Promise.resolve(undefined); },
    showOpenDialog() { return Promise.resolve(undefined); },
    setStatusBarMessage() {},
  },
  commands: {
    registerCommand(name, fn) {
      state.commands.set(name, fn);
      return new Disposable(() => state.commands.delete(name));
    },
    async executeCommand(name, ...args) {
      if (name === 'setContext') {
        state.context.set(args[0], args[1]);
        return undefined;
      }
      const fn = state.commands.get(name);
      if (fn) return await fn(...args);
      return undefined;
    },
  },
};

const origLoad = Module._load;
Module._load = function (request, parent, isMain) {
  if (request === 'vscode') return vscode;
  return origLoad.apply(this, arguments);
};

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
function check(cond, msg) {
  if (!cond) throw new Error(msg);
  console.log('[ OK ]', msg);
}

(async () => {
  const ext = require(path.resolve('vscode-extension/src/extension.js'));
  const context = {
    extensionPath: path.resolve('vscode-extension'),
    subscriptions: [],
    workspaceState: { get() { return undefined; }, async update() {} },
  };
  ext.activate(context);
  const required = ['stcMpy.connect', 'stcMpy.disconnect', 'stcMpy.openRepl', 'stcMpy.runFile',
    'stcMpy.uploadFile', 'stcMpy.downloadFile', 'stcMpy.newFile', 'stcMpy.newFolder',
    'stcMpy.renameEntry', 'stcMpy.deleteEntry', 'stcMpy.softReset', 'stcMpy.hardReset',
    'stcMpy.deviceInfo', 'stcMpy.refresh', 'stcMpy.selectPort'];
  check(required.every((c) => state.commands.has(c)), 'commands registered');
  check(state.providers.has('stc-mpy'), 'virtual filesystem registered');

  await vscode.commands.executeCommand('stcMpy.connect');
  check(state.context.get('stcMpy.connected') === true, 'connect sets context');
  check(!!state.status && state.status.text.includes(state.configValues.port), 'status bar shows port');

  const tree = state.treeView.treeDataProvider;
  const rootItems = await tree.getChildren(undefined);
  check(rootItems.length === 1 && rootItems[0].path === '/', 'tree root present');
  const children = await tree.getChildren(rootItems[0]);
  check(Array.isArray(children), 'tree children read');

  const provider = state.providers.get('stc-mpy');
  const uri = Uri.from({ scheme: 'stc-mpy', path: '/ext_probe.bin' });
  const payload = new Uint8Array(300);
  for (let i = 0; i < payload.length; i++) payload[i] = (i * 19 + 3) & 0xff;
  await provider.writeFile(uri, payload, { create: true, overwrite: true });
  const got = await provider.readFile(uri);
  check(Buffer.from(got).equals(Buffer.from(payload)), 'virtual fs write/read roundtrip');
  const st = await provider.stat(uri);
  check(st.size === 300, 'virtual fs stat size');
  const dir = await provider.readDirectory(Uri.from({ scheme: 'stc-mpy', path: '/' }));
  check(dir.some(([n]) => n === 'ext_probe.bin'), 'virtual fs readDirectory');
  const renamed = Uri.from({ scheme: 'stc-mpy', path: '/ext_probe2.bin' });
  await provider.rename(uri, renamed, { overwrite: false });
  await provider.delete(renamed, { recursive: true, useTrash: false });
  const dir2 = await provider.readDirectory(Uri.from({ scheme: 'stc-mpy', path: '/' }));
  check(!dir2.some(([n]) => n === 'ext_probe2.bin'), 'virtual fs rename/delete');

  const infoBefore = state.messages.length;
  await vscode.commands.executeCommand('stcMpy.deviceInfo');
  check(state.messages.length > infoBefore, 'deviceInfo shows message');

  await vscode.commands.executeCommand('stcMpy.openRepl');
  await sleep(400);
  check(state.terminals.length === 1, 'REPL terminal created');
  const term = state.terminals[0];
  let ptyText = '';
  term.pty.onDidWrite((t) => { ptyText += t; });
  ptyText = '';
  term.pty.handleInput('print(11*11)\r');
  const deadline = Date.now() + 5000;
  while (Date.now() < deadline && !ptyText.includes('121')) await sleep(50);
  check(ptyText.includes('121'), 'REPL terminal receives output');
  term.pty.close();
  await sleep(500);
  check(state.context.get('stcMpy.replOpen') === false, 'REPL close clears context');

  await vscode.commands.executeCommand('stcMpy.disconnect');
  check(state.context.get('stcMpy.connected') === false, 'disconnect clears context');
  ext.deactivate();
  for (const d of context.subscriptions) {
    try { d.dispose(); } catch (_) {}
  }
  console.log('EXTENSION MOCK TEST PASS');
})().catch((err) => {
  console.error('FAIL', err);
  try { require(path.resolve('vscode-extension/src/extension.js')).deactivate(); } catch (_) {}
  process.exitCode = 1;
});