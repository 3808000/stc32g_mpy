const vscode = require('vscode');
const path = require('path');
const { MpyClient } = require('./mpyClient');
const { DeviceTreeProvider, deviceUri } = require('./deviceTree');
const { DeviceFileSystemProvider } = require('./virtualFs');
const { ReplPseudoterminal } = require('./replTerminal');

let client = null;
let provider = null;
let treeProvider = null;
let treeView = null;
let output = null;
let statusItem = null;
let context = null;
let replTerminal = null;
let replPty = null;
let refreshTimer = null;

function cfg(resource) {
  return vscode.workspace.getConfiguration('stcMpy', resource);
}

function normRemote(p) {
  if (!p) return '/';
  p = String(p).replace(/\\/g, '/');
  if (!p.startsWith('/')) p = '/' + p;
  if (p.length > 1) p = p.replace(/\/+$/, '');
  return p;
}

function joinRemote(parent, name) {
  const base = normRemote(parent);
  return base === '/' ? '/' + name : base + '/' + name;
}

function parentRemote(p) {
  p = normRemote(p);
  const i = p.lastIndexOf('/');
  return i <= 0 ? '/' : p.slice(0, i);
}

function baseName(p) {
  p = normRemote(p);
  const i = p.lastIndexOf('/');
  return i < 0 ? p : p.slice(i + 1);
}

function remoteUri(p) {
  return deviceUri(normRemote(p));
}

function setContext(key, value) {
  vscode.commands.executeCommand('setContext', key, value);
}

function formatFs(fs) {
  return `${fs.freeSlots}/${fs.totalSlots} 空闲槽位, ${fs.freeBlocks}/${fs.totalBlocks} 空闲块, 块大小 ${fs.blockSize} 字节`;
}

function showError(err) {
  const text = err instanceof Error ? err.message : String(err);
  if (output) output.appendLine(`错误: ${text}`);
  if (text.includes('已取消保存')) {
    vscode.window.showInformationMessage(text);
    return;
  }
  vscode.window.showErrorMessage(`STC MicroPython: ${text}`);
}

function updateStatus() {
  if (!statusItem) return;
  if (client && client.connected) {
    statusItem.text = `$(plug) STC MPY ${client.port || ''}`.trim();
    statusItem.tooltip = `已连接 ${client.port || ''}，点击打开设备菜单`;
  } else {
    statusItem.text = '$(plug) STC MPY';
    statusItem.tooltip = '未连接，点击打开设备菜单';
  }
  statusItem.command = 'stcMpy.statusMenu';
  statusItem.show();
}

function scheduleTreeRefresh() {
  if (refreshTimer) clearTimeout(refreshTimer);
  refreshTimer = setTimeout(() => {
    refreshTimer = null;
    if (treeProvider) treeProvider.refresh();
  }, 150);
}

function handleDisconnected() {
  if (replPty) {
    const pty = replPty;
    replPty = null;
    replTerminal = null;
    pty.hostClose();
    setContext('stcMpy.replOpen', false);
  }
  setContext('stcMpy.connected', false);
  updateStatus();
  if (treeProvider) treeProvider.refresh();
}

async function pickPort(interactive) {
  const configured = String(cfg().get('port', '') || '').trim();
  if (configured) return configured;
  let ports = [];
  try {
    ports = await client.listPorts();
  } catch (err) {
    output.appendLine(`枚举串口失败: ${err.message}`);
  }
  const remembered = context.workspaceState.get('stcMpy.lastPort');
  if (remembered && ports.includes(remembered)) return remembered;
  if (ports.length === 1) return ports[0];
  if (ports.length === 0) {
    throw new Error('未检测到串口。请检查 USB 连接，或在设置 stcMpy.port 中指定串口（如 COM8）。');
  }
  if (!interactive) {
    throw new Error('检测到多个串口，请先运行“选择串口”命令或设置 stcMpy.port。');
  }
  const items = ports.map((p) => ({
    label: p,
    description: p === remembered ? '上次使用' : '',
  }));
  const pick = await vscode.window.showQuickPick(items, {
    placeHolder: '选择 STC32G 串口',
  });
  if (!pick) throw new Error('已取消选择串口');
  return pick.label;
}

async function connectDevice() {
  if (client.connected) return true;
  const port = await pickPort(true);
  const baud = Number(cfg().get('baudrate', 115200)) || 115200;
  const softReset = !!cfg().get('softResetOnConnect', false);
  const res = await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: `连接 ${port}...` },
    () => client.connect(port, baud, softReset)
  );
  await context.workspaceState.update('stcMpy.lastPort', port);
  setContext('stcMpy.connected', true);
  updateStatus();
  treeProvider.refresh();
  output.appendLine(`已连接 ${port} @ ${baud}${softReset ? ' (已软复位)' : ''}`);
  if (res && res.fs) {
    output.appendLine(`文件系统: ${formatFs(res.fs)}`);
  } else if (res && res.fsError) {
    output.appendLine(`文件系统不可用: ${res.fsError}`);
    vscode.window.showWarningMessage(`已连接 ${port}，但文件系统不可用: ${res.fsError}`);
  }
  return true;
}

async function ensureConnected() {
  if (client.connected) return true;
  try {
    await connectDevice();
    return client.connected;
  } catch (err) {
    showError(err);
    return false;
  }
}

async function disconnectDevice() {
  if (replPty) {
    const pty = replPty;
    replPty = null;
    replTerminal = null;
    pty.hostClose();
    setContext('stcMpy.replOpen', false);
  }
  await client.disconnect();
  setContext('stcMpy.connected', false);
  updateStatus();
  treeProvider.refresh();
  output.appendLine('已断开设备连接');
}

function treeItemRemotePath(arg) {
  if (!arg) return null;
  if (arg.scheme === 'stc-mpy') return normRemote(arg.path || '/');
  if (arg.entryType) return normRemote(arg.path || '/');
  if (typeof arg.path === 'string' && arg.path.startsWith('/') && arg.scheme === undefined) {
    return normRemote(arg.path);
  }
  return null;
}

function dirFromTreeArg(arg) {
  if (arg && arg.entryType) {
    if (arg.entryType === 'dir') return normRemote(arg.path);
    return parentRemote(arg.path);
  }
  const rp = treeItemRemotePath(arg);
  if (rp) return rp;
  return '/';
}

function validateEntryName(value) {
  if (!value || !value.trim()) return '名称不能为空';
  if (value.includes('/') || value.includes('\\')) return '名称不能包含路径分隔符';
  if (value.includes('\0')) return '名称包含非法字符';
  return null;
}

function validatePortName(value) {
  if (!value || !value.trim()) return '名称不能为空';
  if (value.includes('/')) return '名称不能包含 /';
  return null;
}

function shouldIgnoreUploadName(name) {
  if (name.startsWith('.')) return true;
  if (name === 'node_modules' || name === '__pycache__') return true;
  return name.startsWith('build-');
}

async function writeAndReport(target, buffer, label) {
  await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: `上传 ${target}...` },
    async () => {
      await vscode.workspace.fs.writeFile(remoteUri(target), new Uint8Array(buffer));
    }
  );
  output.appendLine(`已上传 ${label || '文件'} -> ${target} (${buffer.length} 字节)`);
  vscode.window.setStatusBarMessage(`已上传 ${target}`, 3000);
}

function remotePathForLocal(localUri, fileName) {
  const mode = cfg().get('uploadPathMode', 'workspaceRelative');
  if (mode === 'workspaceRelative' && localUri.scheme === 'file') {
    const wf = vscode.workspace.getWorkspaceFolder(localUri);
    if (wf) {
      const rel = path.relative(wf.uri.fsPath, localUri.fsPath).split(path.sep).join('/');
      if (rel && !rel.startsWith('..')) return normRemote('/' + rel);
    }
  }
  return normRemote('/' + fileName);
}

async function commandUploadFile(resource) {
  if (!(await ensureConnected())) return;
  const editor = vscode.window.activeTextEditor;
  let localUri = null;
  let content = null;
  let label = '';
  let fileName = '';

  if (resource && resource.scheme && resource.scheme !== 'stc-mpy' && resource.path !== undefined) {
    localUri = resource;
  }

  if (localUri) {
    if (editor && editor.document.uri.toString() === localUri.toString()) {
      content = Buffer.from(editor.document.getText(), 'utf8');
    } else {
      const bytes = await vscode.workspace.fs.readFile(localUri);
      content = Buffer.from(bytes);
    }
    label = localUri.scheme === 'file' ? localUri.fsPath : (localUri.path || 'untitled');
    fileName = localUri.scheme === 'file'
      ? path.basename(localUri.fsPath)
      : path.posix.basename(localUri.path || 'untitled.py');
  } else if (editor) {
    localUri = editor.document.uri;
    content = Buffer.from(editor.document.getText(), 'utf8');
    label = editor.document.fileName;
    fileName = localUri.scheme === 'file'
      ? path.basename(localUri.fsPath)
      : path.posix.basename(localUri.path || 'untitled.py');
  } else {
    vscode.window.showInformationMessage('没有可上传的文件。请打开一个文件或在资源管理器中右键选择。');
    return;
  }

  let target;
  if (localUri.scheme === 'untitled') {
    const name = await vscode.window.showInputBox({
      prompt: '设备上的文件名',
      value: fileName,
      validateInput: validatePortName,
    });
    if (!name) return;
    target = normRemote('/' + name);
  } else {
    target = remotePathForLocal(localUri, fileName);
  }
  await writeAndReport(target, content, label);
}

async function walkLocalFiles(dirUri, relPrefix, result) {
  const entries = await vscode.workspace.fs.readDirectory(dirUri);
  for (const [name, type] of entries) {
    if (shouldIgnoreUploadName(name)) continue;
    const childUri = vscode.Uri.joinPath(dirUri, name);
    const rel = relPrefix ? `${relPrefix}/${name}` : name;
    if (type & vscode.FileType.Directory) {
      await walkLocalFiles(childUri, rel, result);
    } else if (type & vscode.FileType.File) {
      result.push({ uri: childUri, rel });
    }
  }
}

async function commandUploadFolder(resource) {
  let folderUri = null;
  if (resource && resource.scheme === 'file') {
    folderUri = resource;
  } else {
    const pick = await vscode.window.showOpenDialog({
      canSelectFiles: false,
      canSelectFolders: true,
      canSelectMany: false,
      openLabel: '选择要上传的文件夹',
    });
    if (!pick || !pick[0]) return;
    folderUri = pick[0];
  }
  if (!(await ensureConnected())) return;

  const wf = vscode.workspace.getWorkspaceFolder(folderUri);
  let prefix;
  if (wf && folderUri.fsPath === wf.uri.fsPath) {
    prefix = '/';
  } else if (wf) {
    const rel = path.relative(wf.uri.fsPath, folderUri.fsPath).split(path.sep).join('/');
    prefix = normRemote('/' + rel);
  } else {
    prefix = normRemote('/' + path.basename(folderUri.fsPath));
  }

  const files = [];
  await walkLocalFiles(folderUri, '', files);
  if (files.length === 0) {
    vscode.window.showInformationMessage('文件夹中没有可上传的文件。');
    return;
  }
  if (files.length > 16) {
    const choice = await vscode.window.showWarningMessage(
      `所选文件夹有 ${files.length} 个文件`,
      {
        modal: true,
        detail: '设备文件系统只有 16 个文件/目录槽位，目录也占用槽位。上传可能中途因空间不足而失败。',
      },
      '继续'
    );
    if (choice !== '继续') return;
  }

  await vscode.window.withProgress(
    {
      location: vscode.ProgressLocation.Notification,
      title: `上传文件夹到 ${prefix}`,
      cancellable: false,
    },
    async (progress) => {
      let done = 0;
      for (const item of files) {
        const target = joinRemote(prefix, item.rel);
        progress.report({
          message: `${done + 1}/${files.length} ${item.rel}`,
          increment: 100 / files.length,
        });
        const bytes = await vscode.workspace.fs.readFile(item.uri);
        await vscode.workspace.fs.writeFile(remoteUri(target), bytes);
        done++;
      }
      output.appendLine(`已上传 ${done} 个文件到 ${prefix}`);
    }
  );
  vscode.window.showInformationMessage(`已上传 ${files.length} 个文件到 ${prefix}`);
}

function defaultDownloadUri(remotePath) {
  const folders = vscode.workspace.workspaceFolders;
  const baseDir = folders && folders.length > 0
    ? folders[0].uri.fsPath
    : require('os').homedir();
  return vscode.Uri.file(path.join(baseDir, baseName(remotePath) || 'device.bin'));
}

async function downloadRecursive(remotePath, localDirUri, progress) {
  const entries = await client.listdir(remotePath);
  for (const entry of entries) {
    const childLocal = vscode.Uri.joinPath(localDirUri, entry.name);
    if (entry.type === 'dir') {
      await vscode.workspace.fs.createDirectory(childLocal);
      await downloadRecursive(entry.path, childLocal, progress);
    } else {
      progress.report({ message: entry.path });
      const bytes = await vscode.workspace.fs.readFile(remoteUri(entry.path));
      await vscode.workspace.fs.writeFile(childLocal, bytes);
    }
  }
}

async function commandDownloadFile(arg) {
  let rp = treeItemRemotePath(arg);
  if (!rp) {
    const editor = vscode.window.activeTextEditor;
    if (editor && editor.document.uri.scheme === 'stc-mpy') {
      rp = normRemote(editor.document.uri.path);
    }
  }
  if (!rp) {
    vscode.window.showInformationMessage('请在设备文件树中选择文件。');
    return;
  }
  if (!(await ensureConnected())) return;
  const st = await client.stat(rp);
  if (st.type === 'dir') {
    const target = await vscode.window.showOpenDialog({
      canSelectFiles: false,
      canSelectFolders: true,
      canSelectMany: false,
      openLabel: '选择下载目录',
    });
    if (!target || !target[0]) return;
    const localRoot = vscode.Uri.joinPath(target[0], baseName(rp) || 'stc32g-device');
    await vscode.workspace.fs.createDirectory(localRoot);
    await vscode.window.withProgress(
      { location: vscode.ProgressLocation.Notification, title: `下载 ${rp}` },
      async (progress) => {
        await downloadRecursive(rp, localRoot, progress);
      }
    );
    vscode.window.showInformationMessage(`已下载目录 ${rp}`);
    return;
  }
  const bytes = await vscode.workspace.fs.readFile(remoteUri(rp));
  const localUri = await vscode.window.showSaveDialog({
    defaultUri: defaultDownloadUri(rp),
    saveLabel: '下载',
  });
  if (!localUri) return;
  await vscode.workspace.fs.writeFile(localUri, bytes);
  output.appendLine(`已下载 ${rp} -> ${localUri.fsPath || localUri.path} (${bytes.length} 字节)`);
  vscode.window.showInformationMessage(`已下载 ${rp}`);
}

async function commandDownloadFolder(arg) {
  const rp = treeItemRemotePath(arg);
  if (!rp) {
    vscode.window.showInformationMessage('请在设备文件树中选择一个目录。');
    return;
  }
  if (!(await ensureConnected())) return;
  const st = await client.stat(rp);
  if (st.type !== 'dir') {
    await commandDownloadFile(arg);
    return;
  }
  const target = await vscode.window.showOpenDialog({
    canSelectFiles: false,
    canSelectFolders: true,
    canSelectMany: false,
    openLabel: '选择下载目录',
  });
  if (!target || !target[0]) return;
  const localRoot = vscode.Uri.joinPath(target[0], baseName(rp) || 'stc32g-device');
  await vscode.workspace.fs.createDirectory(localRoot);
  await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: `下载 ${rp}` },
    async (progress) => {
      await downloadRecursive(rp, localRoot, progress);
    }
  );
  vscode.window.showInformationMessage(`已下载目录 ${rp}`);
}

async function commandNewFile(arg) {
  if (!(await ensureConnected())) return;
  const dir = dirFromTreeArg(arg);
  const name = await vscode.window.showInputBox({
    prompt: `在 ${dir} 中新建文件`,
    placeHolder: '例如 main.py',
    validateInput: validateEntryName,
  });
  if (!name) return;
  const target = joinRemote(dir, name);
  await vscode.workspace.fs.writeFile(remoteUri(target), new Uint8Array());
  output.appendLine(`已创建文件 ${target}`);
  await vscode.window.showTextDocument(remoteUri(target));
}

async function commandNewFolder(arg) {
  if (!(await ensureConnected())) return;
  const dir = dirFromTreeArg(arg);
  const name = await vscode.window.showInputBox({
    prompt: `在 ${dir} 中新建文件夹`,
    validateInput: validateEntryName,
  });
  if (!name) return;
  const target = joinRemote(dir, name);
  await vscode.workspace.fs.createDirectory(remoteUri(target));
  output.appendLine(`已创建目录 ${target}`);
}

async function commandRenameEntry(arg) {
  const rp = treeItemRemotePath(arg);
  if (!rp || rp === '/') {
    vscode.window.showInformationMessage('请选择要重命名的文件或目录。');
    return;
  }
  if (!(await ensureConnected())) return;
  const current = baseName(rp);
  const name = await vscode.window.showInputBox({
    prompt: `重命名 ${rp}`,
    value: current,
    validateInput: validateEntryName,
  });
  if (!name || name === current) return;
  const target = joinRemote(parentRemote(rp), name);
  await vscode.workspace.fs.rename(remoteUri(rp), remoteUri(target), { overwrite: false });
  output.appendLine(`已重命名 ${rp} -> ${target}`);
}

async function commandDeleteEntry(arg) {
  const rp = treeItemRemotePath(arg);
  if (!rp || rp === '/') {
    vscode.window.showInformationMessage('请选择要删除的文件或目录。');
    return;
  }
  if (!(await ensureConnected())) return;
  const st = await client.stat(rp);
  const isDir = st.type === 'dir';
  const choice = await vscode.window.showWarningMessage(
    isDir ? `确定删除目录 ${rp} 及其全部内容吗？` : `确定删除文件 ${rp} 吗？`,
    { modal: true },
    '删除'
  );
  if (choice !== '删除') return;
  await vscode.workspace.fs.delete(remoteUri(rp), { recursive: true, useTrash: false });
  output.appendLine(`已删除 ${rp}`);
}

function appendOutputBuffer(buffer) {
  const text = buffer.toString('utf8');
  if (!text) return;
  output.append(text);
  if (!text.endsWith('\n')) output.appendLine('');
}

async function commandRunFile(resource) {
  if (!(await ensureConnected())) return;
  const editor = vscode.window.activeTextEditor;
  const remote = treeItemRemotePath(resource);
  let source = null;
  let label = '';

  if (remote) {
    if (editor && editor.document.uri.scheme === 'stc-mpy' &&
        normRemote(editor.document.uri.path) === remote) {
      source = editor.document.getText();
    } else {
      const bytes = await vscode.workspace.fs.readFile(remoteUri(remote));
      source = Buffer.from(bytes).toString('utf8');
    }
    label = remote;
  } else if (resource && resource.scheme && resource.scheme !== 'stc-mpy') {
    if (editor && editor.document.uri.toString() === resource.toString()) {
      source = editor.document.getText();
      label = editor.document.fileName;
    } else {
      const bytes = await vscode.workspace.fs.readFile(resource);
      source = Buffer.from(bytes).toString('utf8');
      label = resource.fsPath || resource.path;
    }
  } else if (editor) {
    source = editor.document.getText();
    label = editor.document.uri.scheme === 'stc-mpy'
      ? editor.document.uri.path
      : editor.document.fileName;
  } else {
    vscode.window.showInformationMessage('没有可运行的脚本。');
    return;
  }

  const timeout = Number(cfg().get('runTimeoutSeconds', 30)) || 30;
  output.show(true);
  output.appendLine(`> 在设备上运行 ${label} (${Buffer.byteLength(source, 'utf8')} 字节)`);
  try {
    const res = await vscode.window.withProgress(
      { location: vscode.ProgressLocation.Notification, title: `在设备上运行 ${label}...` },
      () => client.run(source, timeout)
    );
    appendOutputBuffer(res.stdout);
    appendOutputBuffer(res.stderr);
    if (!res.ok) {
      vscode.window.showWarningMessage('脚本执行出错，详见“STC MicroPython”输出面板。');
    } else {
      output.appendLine(`[完成] ${label}`);
    }
  } catch (err) {
    output.appendLine(`运行失败: ${err.message}`);
    throw err;
  }
}

function replIsOpen() {
  return !!replPty;
}

async function commandOpenRepl() {
  if (!(await ensureConnected())) return;
  if (replTerminal && replPty) {
    replTerminal.show();
    return;
  }
  const pty = new ReplPseudoterminal(client, output, () => {
    if (replPty === pty) {
      replPty = null;
      replTerminal = null;
      setContext('stcMpy.replOpen', false);
    }
  });
  const term = vscode.window.createTerminal({
    name: `STC MicroPython REPL (${client.port || '设备'})`,
    pty,
  });
  replPty = pty;
  replTerminal = term;
  term.show();
  setContext('stcMpy.replOpen', true);
}

async function commandSoftReset() {
  if (!(await ensureConnected())) return;
  if (replIsOpen()) {
    vscode.window.showWarningMessage('请先关闭 REPL 终端再复位设备。');
    return;
  }
  await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: '软复位设备...' },
    () => client.reset(false)
  );
  output.appendLine('设备已软复位');
  treeProvider.refresh();
}

async function commandHardReset() {
  if (!(await ensureConnected())) return;
  if (replIsOpen()) {
    vscode.window.showWarningMessage('请先关闭 REPL 终端再复位设备。');
    return;
  }
  await vscode.window.withProgress(
    { location: vscode.ProgressLocation.Notification, title: '硬件复位设备并重新连接...' },
    () => client.reset(true)
  );
  output.appendLine('设备已硬件复位并重新连接');
  treeProvider.refresh();
}

async function commandDeviceInfo() {
  if (!(await ensureConnected())) return;
  const info = await client.info();
  const lines = [];
  lines.push(`端口: ${info.port || client.port || ''}`);
  if (info.platform) lines.push(`平台: ${info.platform}`);
  if (info.version) lines.push(`版本: ${info.version}`);
  if (info.memFree !== undefined) lines.push(`空闲堆: ${info.memFree} 字节`);
  if (info.fs) {
    lines.push(`空闲槽位: ${info.fs.freeSlots}/${info.fs.totalSlots}`);
    lines.push(`空闲存储块: ${info.fs.freeBlocks}/${info.fs.totalBlocks}，块大小 ${info.fs.blockSize} 字节`);
    lines.push(`单段路径上限: ${info.fs.maxName} 字节`);
  } else if (info.fsError) {
    lines.push(`文件系统错误: ${info.fsError}`);
  }
  output.appendLine('--- 设备信息 ---');
  output.appendLine(lines.join('\n'));
  output.appendLine('----------------');
  vscode.window.showInformationMessage(
    `STC32G ${info.platform || ''}: ${info.fs ? `空闲槽位 ${info.fs.freeSlots}/${info.fs.totalSlots}` : (info.fsError || '文件系统不可用')}`
  );
}

async function commandSelectPort() {
  const ports = await client.listPorts();
  if (!ports.length) {
    vscode.window.showWarningMessage('未检测到串口。');
    return;
  }
  const remembered = context.workspaceState.get('stcMpy.lastPort');
  const configured = String(cfg().get('port', '') || '').trim();
  const items = ports.map((p) => ({
    label: p,
    description: p === configured ? '设置 stcMpy.port' : (p === remembered ? '上次使用' : ''),
  }));
  const pick = await vscode.window.showQuickPick(items, { placeHolder: '选择 STC32G 串口' });
  if (!pick) return;
  await context.workspaceState.update('stcMpy.lastPort', pick.label);
  if (configured) {
    vscode.window.showInformationMessage(
      `已选择 ${pick.label}。注意设置 stcMpy.port=${configured} 仍然优先，清空该设置后选择才会生效。`
    );
  } else if (client.connected) {
    vscode.window.showInformationMessage(`已选择 ${pick.label}，重新连接后生效。`);
  } else {
    vscode.window.showInformationMessage(`已选择串口 ${pick.label}。`);
  }
}

async function commandStatusMenu() {
  const items = [];
  if (client.connected) {
    items.push({ label: '$(terminal) 打开 REPL 终端', command: 'stcMpy.openRepl' });
    items.push({ label: '$(refresh) 刷新设备文件', command: 'stcMpy.refresh' });
    items.push({ label: '$(cloud-upload) 上传当前文件', command: 'stcMpy.uploadFile' });
    items.push({ label: '$(play) 运行当前文件', command: 'stcMpy.runFile' });
    items.push({ label: '$(sync) 软复位', command: 'stcMpy.softReset' });
    items.push({ label: '$(debug-restart) 硬件复位', command: 'stcMpy.hardReset' });
    items.push({ label: '$(info) 设备信息', command: 'stcMpy.deviceInfo' });
    items.push({ label: '$(debug-disconnect) 断开连接', command: 'stcMpy.disconnect' });
  } else {
    items.push({ label: '$(plug) 连接设备', command: 'stcMpy.connect' });
    items.push({ label: '$(settings-gear) 选择串口', command: 'stcMpy.selectPort' });
  }
  const pick = await vscode.window.showQuickPick(items, { placeHolder: 'STC MicroPython' });
  if (pick) await vscode.commands.executeCommand(pick.command);
}

function registerCommand(name, handler) {
  context.subscriptions.push(
    vscode.commands.registerCommand(name, async (...args) => {
      try {
        return await handler(...args);
      } catch (err) {
        showError(err);
      }
    })
  );
}

function activate(extensionContext) {
  context = extensionContext;
  output = vscode.window.createOutputChannel('STC MicroPython');
  extensionContext.subscriptions.push(output);

  client = new MpyClient(extensionContext, output);
  provider = new DeviceFileSystemProvider(client, output);
  extensionContext.subscriptions.push(
    vscode.workspace.registerFileSystemProvider('stc-mpy', provider, {
      isCaseSensitive: true,
      isReadonly: false,
    })
  );

  treeProvider = new DeviceTreeProvider(client, output);
  treeView = vscode.window.createTreeView('stcMpy.deviceFiles', {
    treeDataProvider: treeProvider,
    showCollapseAll: true,
  });
  treeProvider.setView(treeView);
  extensionContext.subscriptions.push(treeView);

  extensionContext.subscriptions.push(
    provider.onDidChangeFile(() => scheduleTreeRefresh())
  );

  statusItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 100);
  extensionContext.subscriptions.push(statusItem);

  setContext('stcMpy.connected', false);
  setContext('stcMpy.replOpen', false);
  updateStatus();

  client.on('disconnected', handleDisconnected);
  client.on('replError', (message) => output.appendLine(`[REPL] ${message}`));

  registerCommand('stcMpy.connect', async () => {
    if (client.connected) {
      vscode.window.showInformationMessage(`已连接到 ${client.port}`);
      return;
    }
    await connectDevice();
  });
  registerCommand('stcMpy.disconnect', disconnectDevice);
  registerCommand('stcMpy.selectPort', commandSelectPort);
  registerCommand('stcMpy.refresh', async () => {
    if (!client.connected) {
      vscode.window.showInformationMessage('请先连接设备。');
      return;
    }
    treeProvider.refresh();
  });
  registerCommand('stcMpy.openRepl', commandOpenRepl);
  registerCommand('stcMpy.runFile', commandRunFile);
  registerCommand('stcMpy.uploadFile', commandUploadFile);
  registerCommand('stcMpy.uploadFolder', commandUploadFolder);
  registerCommand('stcMpy.downloadFile', commandDownloadFile);
  registerCommand('stcMpy.downloadFolder', commandDownloadFolder);
  registerCommand('stcMpy.newFile', commandNewFile);
  registerCommand('stcMpy.newFolder', commandNewFolder);
  registerCommand('stcMpy.renameEntry', commandRenameEntry);
  registerCommand('stcMpy.deleteEntry', commandDeleteEntry);
  registerCommand('stcMpy.softReset', commandSoftReset);
  registerCommand('stcMpy.hardReset', commandHardReset);
  registerCommand('stcMpy.deviceInfo', commandDeviceInfo);
  registerCommand('stcMpy.statusMenu', commandStatusMenu);

  if (cfg().get('autoConnect', false)) {
    setTimeout(() => {
      if (!client.connected) {
        connectDevice().catch((err) => {
          output.appendLine(`自动连接失败: ${err.message}`);
        });
      }
    }, 600);
  }
}

function deactivate() {
  if (replPty) {
    replPty.hostClose();
    replPty = null;
    replTerminal = null;
  }
  if (client) client.dispose();
}

module.exports = { activate, deactivate };