const vscode = require('vscode');

function formatSize(size) {
  if (typeof size !== 'number' || size < 0) return '';
  if (size < 1024) return `${size} B`;
  if (size < 1024 * 1024) return `${(size / 1024).toFixed(size < 10240 ? 1 : 0)} KiB`;
  return `${(size / (1024 * 1024)).toFixed(1)} MiB`;
}

function deviceUri(remotePath) {
  return vscode.Uri.from({ scheme: 'stc-mpy', path: remotePath });
}

class DeviceTreeItem extends vscode.TreeItem {
  constructor(entry, state, port) {
    super(entry.name, state);
    this.id = `stc-mpy:${entry.path}`;
    this.path = entry.path;
    this.entryType = entry.type;
    this.size = entry.size || 0;
    this.isRoot = !!entry.root;
    this.resourceUri = deviceUri(entry.path);

    if (entry.root) {
      this.contextValue = 'root';
      this.description = port || '';
      this.tooltip = `STC32G 设备 ${port || ''} (/)`;
      this.iconPath = new vscode.ThemeIcon('folder-opened');
      return;
    }

    if (entry.type === 'dir') {
      this.contextValue = 'dir';
      this.tooltip = `${entry.path} (目录)`;
      this.iconPath = new vscode.ThemeIcon('folder');
      return;
    }

    const isPython = entry.name.toLowerCase().endsWith('.py');
    this.contextValue = isPython ? 'filePy' : 'file';
    this.description = formatSize(entry.size);
    this.tooltip = `${entry.path} (${entry.size} 字节)`;
    this.iconPath = new vscode.ThemeIcon(isPython ? 'symbol-method' : 'file');
    this.command = {
      command: 'vscode.open',
      title: '打开',
      arguments: [deviceUri(entry.path)],
    };
  }
}

class DeviceTreeProvider {
  constructor(client, output) {
    this.client = client;
    this.output = output;
    this.cache = new Map();
    this.view = null;
    this.lastError = null;
    this._onDidChangeTreeData = new vscode.EventEmitter();
    this.onDidChangeTreeData = this._onDidChangeTreeData.event;
  }

  setView(view) {
    this.view = view;
  }

  refresh() {
    this.cache.clear();
    this._onDidChangeTreeData.fire();
  }

  getTreeItem(element) {
    return element;
  }

  async getChildren(element) {
    if (!this.client.connected) return [];
    if (!element) {
      const root = {
        name: 'STC32G 设备',
        path: '/',
        type: 'dir',
        size: 0,
        root: true,
      };
      return [
        new DeviceTreeItem(
          root,
          vscode.TreeItemCollapsibleState.Expanded,
          this.client.port
        ),
      ];
    }

    const key = element.path || '/';
    if (!this.cache.has(key)) {
      try {
        const entries = await this.client.listdir(key);
        this.cache.set(key, entries);
        this.lastError = null;
      } catch (err) {
        const message = err && err.message ? err.message : String(err);
        this.output.appendLine(`读取目录 ${key} 失败: ${message}`);
        if (this.lastError !== message) {
          this.lastError = message;
          vscode.window.showWarningMessage(`读取设备目录失败: ${message}`);
        }
        this.cache.set(key, []);
        return [];
      }
    }

    const entries = this.cache.get(key) || [];
    return entries.map((entry) => {
      const state = entry.type === 'dir'
        ? vscode.TreeItemCollapsibleState.Collapsed
        : vscode.TreeItemCollapsibleState.None;
      return new DeviceTreeItem(entry, state, this.client.port);
    });
  }
}

module.exports = { DeviceTreeProvider, DeviceTreeItem, deviceUri, formatSize };