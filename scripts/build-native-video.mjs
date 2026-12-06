// SPDX-License-Identifier: MIT
import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';

export async function buildNativeVideo(directory = '.local/releases') {
  await fs.mkdir(directory, { recursive: true });
  const source = fileURLToPath(new URL('../windows/capture.cpp', import.meta.url));
  const output = path.resolve(directory, 'SharedDesktopCapture.exe');
  const result = spawnSync(process.env.WINDOWS_CXX || 'x86_64-w64-mingw32-g++',
    ['-std=c++17', '-O2', '-s', '-Wall', '-Wextra', '-municode', '-mwindows', '-static', '-static-libgcc', '-static-libstdc++', source, '-o', output + '.next', '-lwinhttp', '-lcrypt32', '-ld3d11', '-ldxgi', '-lmfplat', '-lmfuuid', '-lwmcodecdspuuid', '-lole32', '-loleaut32', '-luuid', '-lgdi32', '-luser32', '-lavrt'],
    { encoding: 'utf8', timeout: 120000 });
  if (result.error || result.status !== 0) throw new Error(`Native video build failed: ${result.error?.message || result.stderr}`);
  await fs.rename(output + '.next', output);
  const bytes = await fs.readFile(output);
  const manifest = { name: 'SharedDesktopCapture', version: 2, platform: 'windows-x64', sha256: createHash('sha256').update(bytes).digest('hex'), bytes: bytes.length, sourceLicense: 'MIT', runtimeLicense: 'GPL-3.0-or-later WITH GCC-exception-3.1 and MinGW runtime notices', systemApis: ['DXGI', 'Media Foundation', 'WASAPI', 'WinHTTP'] };
  await fs.writeFile(output + '.json', JSON.stringify(manifest, null, 2));
  console.log(JSON.stringify(manifest)); return { output, ...manifest };
}
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await buildNativeVideo();
