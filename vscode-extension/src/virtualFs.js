const vscode = require('vscode');
const { deviceUri } = require('./deviceTree');

function toFsError(err, uri) {
  const message = err && err.message ? err.message : String(err);
  const errno = err && (err.errno !== undefined ? err.errno : err.code);
  switch (errno) {
    case 2:
      return vscode.FileSystemError.FileNotFound(message);
    case 17:
      return vscode.FileSystemError.FileExists(message);
    case 20:
      return vscode.FileSystemError.FileNotADirectory(message);
    case 21:
      return vscode.FileSystemError.FileIsADirectory(message);
    case 13:
    case 30:
      return vscode.FileSystemError.NoPermissions(message);
    default:
      return vscode.FileSystemError.Unavailable(message);
  }
}

class DeviceFileSystemProvider {
  constructor(client, output) {
    this.client = client;
    this.output = output;
    this._emitter = new vscode.EventEmitter();
    this.onDidChangeFile = this._emitter.event;
  }

  _fire(uri, type) {
    this._emitter.fire([{ type, uri }]);
  }

  watch(uri, options) {
    return new vscode.Disposable(() => {});
  }

  async stat(uri) {
    const remotePath = uri.path || '/';
    if (remotePath === '/') {
      return {
        type: vscode.FileType.Directory,
        ctime: 0,
        mtime: 0,
        size: 0,
      };
    }
    try {
      const st = await this.client.stat(remotePath);
      return {
        type: st.type === 'dir' ? vscode.FileType.Directory : vscode.FileType.File,
        ctime: 0,
        mtime: 0,
        size: st.size || 0,
      };
    } catch (err) {
      throw toFsError(err, uri);
    }
  }

  async readDirectory(uri) {
    const remotePath = uri.path || '/';
    try {
      const entries = await this.client.listdir(remotePath);
      return entries.map((entry) => [
        entry.name,
        entry.type === 'dir' ? vscode.FileType.Directory : vscode.FileType.File,
      ]);
    } catch (err) {
      throw toFsError(err, uri);
    }
  }

  async readFile(uri) {
    try {
      const data = await this.client.readFile(uri.path || '/');
      return new Uint8Array(data);
    } catch (err) {
      throw toFsError(err, uri);
    }
  }

  _isSpaceError(err) {
    if (!err) return false;
    if (err.errno === 28 || err.code === 'ENOSPC') return true;
    const message = String(err.message || '');
    return /ENOSPC|no space|too many files/i.test(message);
  }

  async writeFile(uri, content, options) {
    const remotePath = uri.path || '/';
    const cfg = vscode.workspace.getConfiguration('stcMpy', uri);
    const verify = cfg.get('verifyUpload', true);
    const chunkSize = cfg.get('chunkSize', 512);
    const parents = cfg.get('autoCreateDirectories', true);
    const safe = cfg.get('safeUpload', true);
    const buffer = Buffer.from(content);
    const opts = { verify, parents, chunkSize, direct: false };

    try {
      let result;
      if (!safe) {
        opts.direct = true;
        result = await this.client.writeFile(remotePath, buffer, opts);
      } else {
        try {
          result = await this.client.writeFile(remotePath, buffer, opts);
        } catch (err) {
          if (!this._isSpaceError(err)) throw err;
          let exists = true;
          try {
            await this.client.stat(remotePath);
          } catch (statErr) {
            if (statErr.errno === 2) exists = false;
            else throw statErr;
          }
          if (!exists) throw err;
          const choice = await vscode.window.showWarningMessage(
            `无法安全保存 ${remotePath}`,
            {
              modal: true,
              detail: `安全上传需要额外的临时空间或槽位（${err.message}）。\n直接覆盖写入会先清空原文件，传输中断可能导致文件损坏。`,
            },
            '直接覆盖写入'
          );
          if (choice !== '直接覆盖写入') {
            throw vscode.FileSystemError.NoPermissions('已取消保存（设备空间不足）');
          }
          opts.direct = true;
          result = await this.client.writeFile(remotePath, buffer, opts);
        }
      }
      if (result && result.warning) {
        this.output.appendLine(`警告: ${result.warning}`);
        vscode.window.showWarningMessage(result.warning);
      }
      this._fire(uri, vscode.FileChangeType.Changed);
      return;
    } catch (err) {
      if (err instanceof vscode.FileSystemError) throw err;
      throw toFsError(err, uri);
    }
  }

  async createDirectory(uri) {
    try {
      await this.client.mkdir(uri.path || '/');
      this._fire(uri, vscode.FileChangeType.Created);
    } catch (err) {
      throw toFsError(err, uri);
    }
  }

  async delete(uri, options) {
    const remotePath = uri.path || '/';
    if (remotePath === '/') {
      throw vscode.FileSystemError.NoPermissions('不能删除根目录');
    }
    try {
      const st = await this.client.stat(remotePath);
      if (st.type === 'dir') {
        if (options && options.recursive) {
          const entries = await this.client.listdir(remotePath);
          for (const entry of entries) {
            await this.delete(deviceUri(entry.path), { recursive: true });
          }
        }
        await this.client.rmdir(remotePath);
      } else {
        await this.client.remove(remotePath);
      }
      this._fire(uri, vscode.FileChangeType.Deleted);
    } catch (err) {
      throw toFsError(err, uri);
    }
  }

  async rename(oldUri, newUri, options) {
    try {
      await this.client.rename(oldUri.path || '/', newUri.path || '/');
      this._fire(oldUri, vscode.FileChangeType.Deleted);
      this._fire(newUri, vscode.FileChangeType.Created);
    } catch (err) {
      throw toFsError(err, oldUri);
    }
  }
}

module.exports = { DeviceFileSystemProvider, toFsError };