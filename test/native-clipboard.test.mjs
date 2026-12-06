// SPDX-License-Identifier: MIT
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { once } from 'node:events';
import { setTimeout as delay } from 'node:timers/promises';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { buildClipboard } from '../scripts/build-clipboard.mjs';

test('original X11 clipboard supports UTF-8, ownership replacement, bounded reads and empty text', { skip: process.platform !== 'linux' || spawnSync('which', ['Xvfb']).status !== 0 }, async () => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'shared-clip-'));
  const display = spawn('Xvfb', ['-displayfd', '1', '-screen', '0', '640x480x24', '-nolisten', 'tcp'], { stdio: ['ignore', 'pipe', 'ignore'] });
  try {
    const [data] = await once(display.stdout, 'data'); const env = { ...process.env, DISPLAY: `:${data.toString().trim()}`, XAUTHORITY: '/dev/null' };
    const helper = buildClipboard(directory).output;
    const run = (mode, input) => spawnSync(helper, [mode], { env, input, timeout: 5000, encoding: 'utf8' });
    assert.equal(run('read').stdout, '');
    for (const text of ['你好 🌏\nsecond line', 'replacement', '', '测'.repeat(10000)]) {
      assert.equal(run('write', text).status, 0); const r = run('read'); assert.equal(r.status, 0, r.stderr); assert.equal(r.stdout, text);
    }
    const limit = 'x'.repeat(32768);
    assert.equal(run('write', limit).status, 0);
    const boundary = run('read');
    assert.equal(boundary.status, 0, boundary.stderr);
    assert.equal(boundary.stdout, limit);
    assert.equal(run('write', 'x'.repeat(32769)).status, 3);
    assert.equal(run('read').stdout, limit);
    display.kill(); await once(display, 'exit'); await delay(20);
  } finally { display.kill(); fs.rmSync(directory, { recursive: true, force: true }); }
});
