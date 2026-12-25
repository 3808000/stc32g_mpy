const vscode = require('vscode');
const { TextDecoder } = require('util');

class ReplPseudoterminal {
  constructor(client, output, onClosed) {
    this.client = client;
    this.output = output;
    this.onClosed = onClosed;
    this.writeEmitter = new vscode.EventEmitter();
    this.closeEmitter = new vscode.EventEmitter();
    this.onDidWrite = this.writeEmitter.event;
    this.onDidClose = this.closeEmitter.event;
    this.closed = false;
    this.decoder = new TextDecoder('utf-8');

    this._onData = (buffer) => {
      if (this.closed) return;
      const text = this.decoder.decode(buffer, { stream: true });
      if (text) this.writeEmitter.fire(text);
    };
    this._onReplError = (message) => {
      this._writeText(`\r\n[REPL 错误: ${message}]\r\n`);
    };
    this._onDisconnected = () => {
      this._writeText('\r\n[设备已断开]\r\n');
      this.hostClose();
    };
    client.on('replData', this._onData);
    client.on('replError', this._onReplError);
    client.on('disconnected', this._onDisconnected);
  }

  _writeText(text) {
    if (this.closed) return;
    this.writeEmitter.fire(String(text).replace(/\r?\n/g, '\r\n'));
  }

  _detach() {
    this.client.removeListener('replData', this._onData);
    this.client.removeListener('replError', this._onReplError);
    this.client.removeListener('disconnected', this._onDisconnected);
  }

  async open() {
    try {
      const res = await this.client.replOpen();
      if (res.output && res.output.length) {
        const text = this.decoder.decode(res.output, { stream: true });
        if (text && !this.closed) this.writeEmitter.fire(text);
      }
    } catch (err) {
      this._writeText(`\r\n[无法打开 REPL: ${err.message}]\r\n`);
      this.hostClose();
    }
  }

  handleInput(data) {
    if (this.closed) return;
    const buffer = Buffer.from(data, 'utf8');
    this.client.replInput(buffer).catch((err) => {
      this._writeText(`\r\n[发送失败: ${err.message}]\r\n`);
    });
  }

  setDimensions(dimensions) {}

  // Called by VS Code when the user closes the terminal.
  close() {
    if (this.closed) return;
    this.closed = true;
    this._detach();
    this.closeEmitter.fire();
    if (this.client.connected) {
      this.client.replClose()
        .catch(() => {})
        .finally(() => {
          if (this.onClosed) this.onClosed();
        });
    } else if (this.onClosed) {
      this.onClosed();
    }
  }

  // Called by the extension when disconnecting / device vanished.
  hostClose() {
    if (this.closed) return;
    this.closed = true;
    this._detach();
    this.closeEmitter.fire();
    if (this.onClosed) this.onClosed();
  }
}

module.exports = { ReplPseudoterminal };