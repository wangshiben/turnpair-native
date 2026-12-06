// SPDX-License-Identifier: MIT
import { buildNativeVideo } from './build-native-video.mjs';
import { buildWindowsProbe } from './build-windows-probe.mjs';
import { buildGamepad } from './build-gamepad.mjs';
import { buildClipboard } from './build-clipboard.mjs';

const target = process.argv[2];
const directory = process.argv[3] || '.local/releases';
if (target === 'windows') {
  await buildNativeVideo(directory);
  await buildWindowsProbe(directory);
  await buildGamepad(directory, true);
} else if (target === 'linux') {
  await buildGamepad(directory, false);
  console.log(JSON.stringify(buildClipboard(directory)));
} else {
  throw new Error('Usage: node scripts/build.mjs windows|linux [output-directory]');
}
