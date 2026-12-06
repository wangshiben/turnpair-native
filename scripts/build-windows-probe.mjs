// SPDX-License-Identifier: MIT
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

export async function buildWindowsProbe(directory = '.local/releases') {
  const source = fileURLToPath(new URL('../windows/frame-probe.c', import.meta.url));
  const output = path.resolve(directory, 'SharedDesktopFrameProbe.exe');
  await fs.mkdir(path.dirname(output), { recursive: true });
  const result = spawnSync(process.env.WINDOWS_CC || 'x86_64-w64-mingw32-gcc',
    ['-std=c11', '-Os', '-s', '-Wall', '-Wextra', '-Werror', '-municode', '-mwindows', source, '-o', output + '.next', '-lgdi32', '-luser32', '-lshell32', '-lwinmm'],
    { encoding: 'utf8', timeout: 60_000 });
  if (result.error || result.status !== 0) throw new Error(`Windows FPS helper compilation failed (requires MinGW-w64): ${result.error?.message || result.stderr}`);
  await fs.rename(output + '.next', output);
  console.log(`Compiled Windows x64 FPS helper: ${output} (${(await fs.stat(output)).size} bytes)`);
  return output;
}
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await buildWindowsProbe();
