// SPDX-License-Identifier: MIT
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';

const dllSha256 = '2bf0cb1d809039573c922737d298a1653d4dbc61408060ff45a9bcfde82e97d2';
// ViGEmClient 采用 MIT 许可，此处固定使用 vgamepad 分发的 x64 DLL。
const dllUrl = 'https://api.github.com/repos/yannbouteiller/vgamepad/git/blobs/7fc330a0cbe1f860b70212cc2164e4f840a9eb32';
export async function buildGamepad(directory = '.local/releases', windows = true) {
  await fs.mkdir(directory, { recursive: true });
  const source = fileURLToPath(new URL('../gamepad.c', import.meta.url));
  const output = path.resolve(directory, windows ? 'SharedDesktopGamepad.exe' : 'shared-desktop-gamepad-linux-x64');
  const cc = windows ? process.env.WINDOWS_CC || 'x86_64-w64-mingw32-gcc' : process.env.CC || 'cc';
  const result = spawnSync(cc, ['-std=c11', '-Os', '-s', '-Wall', '-Wextra', '-Werror', ...(windows ? ['-mwindows'] : []), source, '-o', output + '.next'], { encoding: 'utf8', timeout: 60_000 });
  if (result.error || result.status !== 0) throw new Error(`Gamepad compilation failed: ${result.error?.message || result.stderr}`);
  await fs.rename(output + '.next', output);
  if (windows) {
    const dll = path.resolve(directory, 'ViGEmClient.dll');
    const valid = bytes => createHash('sha256').update(bytes).digest('hex') === dllSha256;
    let cached; try { cached = await fs.readFile(dll); } catch { /* 获取指定版本的依赖 */ }
    if (!cached || !valid(cached)) {
      const response = await fetch(dllUrl, { signal: AbortSignal.timeout(30_000), headers: { 'User-Agent': 'shared-agent-desktop' } });
      if (!response.ok) throw new Error(`ViGEmClient download failed: ${response.status}`);
      const payload = await response.json(), bytes = Buffer.from(payload.content, 'base64');
      if (!valid(bytes)) throw new Error('ViGEmClient checksum mismatch');
      await fs.writeFile(dll, bytes);
    }
  }
  console.log(`Compiled ${windows ? 'Windows' : 'Linux'} gamepad helper: ${(await fs.stat(output)).size} bytes`);
  return output;
}
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await buildGamepad(); if (process.platform === 'linux') await buildGamepad('.local/releases', false);
}
