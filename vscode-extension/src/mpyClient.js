const vscode = require('vscode');
const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');
const readline = require('readline');
const { EventEmitter } = require('events');

class MpyError extends Error {
  constructor(message, info = {}) {
    super(message);
    this.name = 'MpyError';
    this.errno = info.errno;
    this.code = info.code;
    this.stdout = info.stdout;
  }
}

function probePython(cmd, args) {
  return new Promise((resolve) => {
    let child = null;
    let done = false;
    let timer = null;
    const finish = (value) => {
      if (done) return;
      done = true;
      if (timer) clearTimeout(timer);
      resolve(value);
      if (child && !child.killed) {
        try { child.kill(); } catch (_) {}
      }
    };
    try {
      child = cp.spawn(
        cmd,
        args.concat(['-I', '-c', 'import sys; print(sys.version_info[0])']),
        { windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] }
      );
    } catch (_) {
      finish(null);
      return;
    }
    let out = '';
    timer = setTimeout(() => finish(null), 2500);
    child.stdout.on('data', (d) => { out += d.toString(); });
    child.on('error', () => finish(null));
    child.on('close', (code) => {
      const first = out.trim().split(/\r?\n/)[0];
      if (code === 0 && first === '3') finish({ cmd, args });
      else finish(null);
    });
  });
}

class MpyClient extends EventEmitter {
  constructor(context, output) {
    super();
    this.context = context;
    this.output = output;
    this.proc = null;
    this.rl = null;
    this.pending = new Map();
    this.nextId = 1;
    this.connected = false;
    this.port = null;
    this.baud = 115200;
    this.replActive = false;
    this._python = null;
    this._pythonConfig = null;
    this.bridgePath = path.join(context.extensionPath, 'py', 'mpy_bridge.py');
  }

  _log(message) {
    if (this.output) this.output.appendLine(`[bridge] ${message}`);
  }

  async _resolvePython() {
    const configured = (vscode.workspace.getConfiguration('stcMpy').get('pythonPath', '') || '').trim();
    if (this._python && this._pythonConfig === configured) return this._python;

    const candidates = [];
    const add = (cmd, args = []) => {
      if (!cmd) return;
      const key = `${cmd} ${args.join(' ')}`;
      if (!candidates.some((c) => `${c.cmd} ${c.args.join(' ')}` === key)) {
        candidates.push({ cmd, args });
      }
    };

    add(configured);
    for (const envName of ['STC_MPY_PYTHON', 'MPY_PYTHON']) {
      if (process.env[envName]) add(process.env[envName]);
    }
    try {
      const pyPath = vscode.workspace.getConfiguration('python').get('defaultInterpreterPath');
      if (typeof pyPath === 'string' && pyPath && !pyPath.includes('${')) add(pyPath);
    } catch (_) {}
    for (const folder of vscode.workspace.workspaceFolders || []) {
      const venv = process.platform === 'win32'
        ? path.join(folder.uri.fsPath, 'Scripts', 'python.exe')
        : path.join(folder.uri.fsPath, 'bin', 'python');
      if (fs.existsSync(venv)) add(venv);
    }

    if (process.platform === 'win32') {
      const home = os.homedir();
      const programs = path.join(home, 'AppData', 'Local', 'Programs', 'Python');
      try {
        for (const name of fs.readdirSync(programs)) {
          const exe = path.join(programs, name, 'python.exe');
          if (fs.existsSync(exe)) add(exe);
        }
      } catch (_) {}
      const dsh = path.join(
        home, '.dsh', 'dsh-runtimes', 'dsh-next-primary-runtime',
        'dependencies', 'python', 'python.exe'
      );
      if (fs.existsSync(dsh)) add(dsh);
      add('py', ['-3']);
      add('python');
      add('python3');
    } else {
      add('python3');
      add('python');
    }

    for (const candidate of candidates) {
      const found = await probePython(candidate.cmd, candidate.args);
      if (found) {
        this._python = found;
        this._pythonConfig = configured;
        return found;
      }
    }
    throw new MpyError(
      '未找到可用的 Python 3。请安装 Python 3，或在设置 stcMpy.pythonPath 中指定 python 可执行文件路径。'
    );
  }

  async _ensureProcess() {
    if (this.proc && !this.proc.killed && this.proc.exitCode === null) return;
    const python = await this._resolvePython();
    const proc = cp.spawn(
      python.cmd,
      python.args.concat(['-I', '-u', this.bridgePath, 'serve']),
      { windowsHide: true, stdio: ['pipe', 'pipe', 'pipe'] }
    );
    this.proc = proc;
    proc.stderr.on('data', (chunk) => {
      const text = chunk.toString().trim();
      if (text) this._log(text);
    });
    proc.on('error', (err) => {
      this._log(`启动 Python 桥失败: ${err.message}`);
    });
    proc.on('exit', (code, signal) => {
      if (this.proc !== proc) return;
      this.proc = null;
      if (this.rl) {
        try { this.rl.close(); } catch (_) {}
        this.rl = null;
      }
      const wasConnected = this.connected;
      this.connected = false;
      this.replActive = false;
      for (const [, item] of this.pending) {
        clearTimeout(item.timer);
        item.reject(new MpyError(`Python 桥已退出 (code=${code}, signal=${signal || ''})`));
      }
      this.pending.clear();
      if (wasConnected) {
        this.port = null;
        this.emit('disconnected');
      }
    });
    const rl = readline.createInterface({ input: proc.stdout });
    this.rl = rl;
    rl.on('line', (line) => this._onLine(line));
  }

  _onLine(line) {
    let msg;
    try {
      msg = JSON.parse(line);
    } catch (_) {
      this._log(`无法解析桥响应: ${line.slice(0, 160)}`);
      return;
    }
    if (msg.event) {
      if (msg.event === 'replData' && msg.data) {
        this.emit('replData', Buffer.from(msg.data, 'base64'));
      } else if (msg.event === 'replError') {
        this.emit('replError', msg.message || 'REPL 错误');
      }
      return;
    }
    if (msg.id === undefined || msg.id === null) return;
    const item = this.pending.get(msg.id);
    if (!item) return;
    this.pending.delete(msg.id);
    clearTimeout(item.timer);
    if (msg.ok) item.resolve(msg.result || {});
    else {
      const info = msg.error || {};
      item.reject(new MpyError(info.message || '设备操作失败', info));
    }
  }

  async request(cmd, args = {}, timeoutMs = 30000) {
    await this._ensureProcess();
    const id = this.nextId++;
    const payload = JSON.stringify({ id, cmd, args }) + '\n';
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new MpyError(`操作超时: ${cmd}`));
      }, timeoutMs);
      this.pending.set(id, { resolve, reject, timer, cmd });
      try {
        this.proc.stdin.write(payload);
      } catch (err) {
        clearTimeout(timer);
        this.pending.delete(id);
        reject(new MpyError(`写入 Python 桥失败: ${err.message}`));
      }
    });
  }

  _killProcess() {
    const proc = this.proc;
    this.proc = null;
    if (this.rl) {
      try { this.rl.close(); } catch (_) {}
      this.rl = null;
    }
    if (proc) {
      try { proc.stdin.end(); } catch (_) {}
      try { proc.kill(); } catch (_) {}
    }
    for (const [, item] of this.pending) {
      clearTimeout(item.timer);
      item.reject(new MpyError('连接已断开'));
    }
    this.pending.clear();
  }

  async connect(port, baudrate, softReset) {
    const result = await this.request(
      'connect',
      { port, baud: baudrate, softReset: !!softReset },
      20000
    );
    this.connected = true;
    this.port = result.port || port;
    this.baud = result.baud || baudrate;
    this.emit('connected', result);
    return result;
  }

  async disconnect() {
    const wasConnected = this.connected;
    this.replActive = false;
    if (this.proc && wasConnected) {
      try {
        await this.request('disconnect', {}, 5000);
      } catch (_) {}
    }
    this._killProcess();
    this.connected = false;
    this.port = null;
    if (wasConnected) this.emit('disconnected');
  }

  async listPorts() {
    const python = await this._resolvePython();
    return new Promise((resolve, reject) => {
      const proc = cp.spawn(
        python.cmd,
        python.args.concat(['-I', this.bridgePath, 'ports']),
        { windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] }
      );
      let out = '';
      let err = '';
      proc.stdout.on('data', (d) => { out += d.toString(); });
      proc.stderr.on('data', (d) => { err += d.toString(); });
      proc.on('error', (e) => reject(new MpyError(`运行 Python 失败: ${e.message}`)));
      proc.on('close', (code) => {
        if (code !== 0) {
          reject(new MpyError(err.trim() || `Python 退出码 ${code}`));
          return;
        }
        try {
          const ports = JSON.parse(out);
          resolve(Array.isArray(ports) ? ports : []);
        } catch (e) {
          reject(new MpyError(`解析串口列表失败: ${e.message}`));
        }
      });
    });
  }

  async listdir(path) {
    const res = await this.request('listdir', { path }, 20000);
    return res.entries || [];
  }

  async stat(path) {
    return this.request('stat', { path }, 15000);
  }

  async statvfs(path = '/') {
    return this.request('statvfs', { path }, 15000);
  }

  async readFile(path) {
    const res = await this.request('readfile', { path }, 120000);
    return Buffer.from(res.data || '', 'base64');
  }

  async writeFile(path, buffer, options = {}) {
    const res = await this.request(
      'writefile',
      {
        path,
        data: buffer.toString('base64'),
        verify: options.verify !== false,
        parents: options.parents !== false,
        chunkSize: options.chunkSize || 512,
        direct: !!options.direct,
      },
      180000
    );
    return res;
  }

  async mkdir(path) {
    await this.request('mkdir', { path }, 15000);
  }

  async rmdir(path) {
    await this.request('rmdir', { path }, 15000);
  }

  async remove(path) {
    await this.request('remove', { path }, 15000);
  }

  async rename(oldPath, newPath) {
    await this.request('rename', { old: oldPath, new: newPath }, 15000);
  }

  async run(source, timeoutSec = 30) {
    const buf = Buffer.isBuffer(source) ? source : Buffer.from(String(source), 'utf8');
    const res = await this.request(
      'run',
      {
        source: buf.toString('base64'),
        timeout: timeoutSec,
      },
      Math.max(15000, (timeoutSec + 15) * 1000)
    );
    return {
      ok: !!res.ok,
      stdout: Buffer.from(res.stdout || '', 'base64'),
      stderr: Buffer.from(res.stderr || '', 'base64'),
    };
  }

  async info() {
    return this.request('info', {}, 20000);
  }

  async reset(hard = false) {
    await this.request('reset', { hard: !!hard }, hard ? 30000 : 15000);
  }

  async replOpen() {
    const res = await this.request('repl_open', {}, 10000);
    this.replActive = true;
    return { output: Buffer.from(res.output || '', 'base64') };
  }

  async replInput(buffer) {
    await this.request(
      'repl_input',
      { data: Buffer.from(buffer).toString('base64') },
      5000
    );
  }

  async replClose() {
    try {
      await this.request('repl_close', {}, 10000);
    } finally {
      this.replActive = false;
    }
  }

  dispose() {
    this._killProcess();
    this.connected = false;
    this.port = null;
  }
}

module.exports = { MpyClient, MpyError };