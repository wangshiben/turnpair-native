// SPDX-License-Identifier: MIT
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
export function buildClipboard(directory = '.local/releases') {
  fs.mkdirSync(directory, { recursive: true });
  const output = path.resolve(directory, 'shared-desktop-clipboard');
  const result = spawnSync(process.env.CC || 'cc', ['-O2', '-Wall', '-Wextra', fileURLToPath(new URL('../linux/clipboard.c', import.meta.url)), '-o', output + '.next', '-lX11'], { encoding: 'utf8' });
  if (result.error || result.status !== 0) throw new Error(result.error?.message || result.stderr);
  fs.renameSync(output + '.next', output); fs.chmodSync(output, 0o755);
  const bytes = fs.readFileSync(output); const manifest = { output, bytes: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex'), license: 'MIT', platform: `linux-${process.arch}` };
  fs.writeFileSync(output + '.json', JSON.stringify(manifest, null, 2)); return manifest;
}
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) console.log(JSON.stringify(buildClipboard()));
