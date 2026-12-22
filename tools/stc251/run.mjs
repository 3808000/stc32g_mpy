// Headless driver for the STC IDE C251 (STC32 251-compatible) C compiler.
// Usage: node run.mjs request.json [result.json]
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));

const pending = new Map();

globalThis.self = globalThis;
if (!globalThis.navigator) globalThis.navigator = {};
if (typeof globalThis.navigator.hardwareConcurrency !== 'number') {
  try { Object.defineProperty(globalThis.navigator, 'hardwareConcurrency', { value: 1 }); } catch {}
}
self.postMessage = (msg) => {
  const id = msg && msg.id;
  if (id != null && pending.has(id)) {
    const { resolve } = pending.get(id);
    pending.delete(id);
    resolve(msg);
  }
};

await import('./compiler/ide.worker.js');

const reqPath = process.argv[2];
const outPath = process.argv[3];
const req = JSON.parse(fs.readFileSync(reqPath, 'utf8'));
const id = String(req.id ?? 1);
req.id = id;
req.mode = req.mode || 'full';
req.ver = req.ver ?? 'headless';
req.proj = req.proj ?? 'stc_mpy';
req.files = req.files || [];
req.libs = req.libs || [];
req.includePaths = req.includePaths || [];
req.defines = req.defines || [];
req.opts = req.opts || {};

const msg = await new Promise((resolve, reject) => {
  pending.set(id, { resolve, reject });
  setTimeout(() => reject(new Error('compile timeout')), 600000);
  self.onmessage({ data: req });
});
if (!msg.ok) {
  console.error('WORKER ERROR:', msg.error || msg);
  process.exit(1);
}
const payload = JSON.stringify({ ok: true, buildVer: msg.buildVer, result: msg.result || {} });
if (outPath) fs.writeFileSync(outPath, payload);
else process.stdout.write(payload + '\n');
process.exit(0);
