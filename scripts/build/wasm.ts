// Build //shot:shot_wasm, the WebAssembly engine, into out/ShotWasm.
//
// The output directory's default toolchain is still the host's: it builds the
// generators that run during the build. The engine is compiled in
// //build/toolchain/wasm:wasm by the Emscripten SDK in third_party/emsdk, and
// its outputs are out/ShotWasm/wasm/shotium.mjs and shotium.wasm. A
// successful build copies both to apps/wasm/dist, where the package loads
// them from.
//
// Usage (from anywhere in the repository):
//
//   pnpm build:wasm
//   pnpm build:wasm --jobs 16 --log out/ShotWasm/build.log
//   pnpm build:wasm --gen-only            # does the graph still parse?
//   pnpm build:wasm --diagnostics         # names and assertions, to debug
//   pnpm build:wasm --target wasm/obj/shot/shot_wasm/shot_wasm.o
//
// A relative --log is resolved against the repository root, as build:engine
// does. ninja runs with -k 0: one pass reports every failing step, so a round
// of fixes can cover all of them before the next pass.

import {createWriteStream, existsSync} from 'node:fs';
import {copyFile, mkdir, readFile, rename, rm, stat, writeFile} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {pipeline} from 'node:stream/promises';

import {cac} from 'cac';
import {execa} from 'execa';
import pRetry, {AbortError} from 'p-retry';
import pc from 'picocolors';

import {PRESETS, repack} from './icu-repack.ts';
import {formatClasses} from '../lib/ninja-log.ts';
import {root} from '../lib/repo.ts';

const outDir = 'out/ShotWasm';
const sdk = 'third_party/emsdk';
// The release the engine is ported against. The SDK's compiler has to accept
// Chromium's sources, so this moves together with the tree's own clang.
const sdkVersion = '7.0.5';

const platformDir: Record<string, string> = {win32: 'win', linux: 'linux64', darwin: 'mac'};
const gn = path.join(
    'buildtools', platformDir[process.platform] ?? 'linux64',
    process.platform === 'win32' ? 'gn.exe' : 'gn');

const cli = cac('pnpm build:wasm')
    .option('--target <name>', 'ninja target inside out/ShotWasm', {default: 'shot:wasm'})
    .option('--jobs <n>', 'ninja -j; a positive integer', {default: 12})
    .option(
        '--log <path>',
        'where ninja output goes; a relative path is resolved against the repository root ' +
            '(default: <tmp>/shot-build-wasm.log)')
    .option('--gen-only', 'stop after gn gen: does the graph still parse?')
    .option(
        '--diagnostics',
        'link with function names and runtime assertions, to read an abort; ' +
            'more than doubles the module');
// Without a default command cac accepts a misspelt flag silently and starts
// the build the flag was meant to skip.
cli.command('', 'build the WebAssembly engine').action(() => {});
cli.help();

function say(message: string): void {
  console.log(message);
}

let options: Record<string, unknown>;
try {
  options = cli.parse().options;
} catch (error) {
  say(pc.red(`build-wasm: ${error instanceof Error ? error.message : String(error)}`));
  say('run with --help for the options');
  process.exit(2);
}
if (options.help) process.exit(0);

const target = String(options.target);
const jobs = Number(options.jobs);
const log = options.log ?
    path.resolve(root, String(options.log)) :
    path.join(os.tmpdir(), 'shot-build-wasm.log');

function lastLines(text: string | undefined, count: number): string {
  return (text ?? '').split(/\r?\n/).filter(Boolean).slice(-count).join('\n');
}

// emcc reads the configuration beside itself when EM_CONFIG is unset, which
// keeps a hand-run ninja working. The paths follow the file, so the SDK
// directory can be moved or shared between checkouts.
const sdkConfig = `# Written by scripts/build/wasm.ts. Paths follow this file so the SDK can move.
import glob
import os

emsdk = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace('\\\\', '/')
LLVM_ROOT = emsdk + '/upstream/bin'
BINARYEN_ROOT = emsdk + '/upstream'
NODE_JS = (glob.glob(emsdk + '/node/*/node.exe') + glob.glob(emsdk + '/node/*/bin/node'))[0].replace('\\\\', '/')
`;

async function prepareSdk(): Promise<boolean> {
  const emscripten = path.join(root, sdk, 'upstream', 'emscripten');
  const versionFile = path.join(emscripten, 'emscripten-version.txt');
  if (!existsSync(versionFile)) {
    say(pc.red(`no Emscripten SDK in ${sdk}`));
    say(`install it with:\n` +
        `  git clone https://github.com/emscripten-core/emsdk ${sdk}\n` +
        `  ${sdk}/emsdk install ${sdkVersion}`);
    return false;
  }
  const found = (await readFile(versionFile, 'utf8')).trim().replace(/"/g, '');
  if (found !== sdkVersion) {
    say(pc.yellow(`Emscripten ${found} in ${sdk}; the engine is ported against ${sdkVersion}`));
  }
  const config = path.join(emscripten, '.emscripten');
  if (!existsSync(config) || await readFile(config, 'utf8') !== sdkConfig) {
    await writeFile(config, sdkConfig);
  }
  return true;
}

// shot.gn sets icu_data_dir_override = "shot", a data set generated from the
// checked-in cast data. The same step as build:engine; an unchanged output is
// left alone so ninja has nothing to redo.
async function repackIcu(): Promise<boolean> {
  const src = path.join(root, 'third_party/icu/cast/icudtl.dat');
  const dst = path.join(root, 'third_party/icu/shot/icudtl.dat');
  const tmp = `${dst}.tmp`;
  if (!existsSync(src)) {
    say(pc.red(`icu: no ${src} -- is third_party/icu synced?`));
    return false;
  }
  await mkdir(path.dirname(dst), {recursive: true});
  try {
    const preset = PRESETS.shot;
    repack(src, tmp, preset.names, preset.prefixes);
  } catch (error) {
    say(pc.red(`icu: repack failed: ${error instanceof Error ? error.message : String(error)}`));
    return false;
  }
  if (existsSync(dst) && (await readFile(tmp)).equals(await readFile(dst))) {
    await rm(tmp);
  } else {
    await rename(tmp, dst);
  }
  return true;
}

class GnGenError extends Error {
  override name = 'GnGenError';
}

// The host toolchain is the Windows one on a Windows host, so gn gen has the
// same environment.x64 race build:engine retries; anything else is a real
// configuration error and stops on the first attempt.
async function gnGen(): Promise<boolean> {
  // Rewritten only when it changes: gn regenerates for a new timestamp, and
  // the diagnostics flag only has to relink.
  const args = path.join(root, outDir, 'args.gn');
  // A Linux host builds its generators as Linux programs, which need the
  // desktop libraries shot-linux.gn turns off; an args file cannot ask which
  // host it is on.
  const wanted = 'import("//build/args/shot-wasm.gn")\n' +
      (process.platform === 'linux' ? 'import("//build/args/shot-wasm-linux-host.gn")\n' : '') +
      (options.diagnostics ? 'shot_wasm_diagnostics = true\n' : '');
  if (!existsSync(args) || await readFile(args, 'utf8') !== wanted) {
    await mkdir(path.dirname(args), {recursive: true});
    await writeFile(args, wanted);
  }
  try {
    await pRetry(async (attempt) => {
      const result = await execa(gn, ['gen', outDir], {cwd: root, reject: false, all: true});
      if (result.exitCode === 0) {
        say(`gn gen OK (attempt ${attempt}): ${lastLines(result.all, 2).replace(/\r?\n/g, ' ')}`);
        return;
      }
      if (!/PermissionError/.test(result.all ?? '')) {
        throw new AbortError(new GnGenError(
            `gn gen FAILED (attempt ${attempt})\n${lastLines(result.all, 25)}`));
      }
      throw new Error('environment.x64 race');
    }, {retries: 7, factor: 1, minTimeout: 0});
    return true;
  } catch (error) {
    say(pc.red(
        error instanceof GnGenError ?
            error.message :
            'gn gen: gave up after 8 attempts on the environment.x64 race'));
    return false;
  }
}

async function ninja(): Promise<number> {
  const subprocess = execa(
      'ninja', ['-C', outDir, target, '-j', String(jobs), '-k', '0'],
      {cwd: root, reject: false, all: true, buffer: false});
  const [, result] = await Promise.all([
    pipeline(subprocess.all!, createWriteStream(log)),
    subprocess,
  ]);
  return result.exitCode ?? 1;
}

// The module and its loader, where apps/wasm imports them from. Copied
// rather than read out of the build directory so the package does not depend
// on where that is.
async function stage(): Promise<void> {
  const from = path.join(root, outDir, 'wasm');
  const to = path.join(root, 'apps/wasm/dist');
  await mkdir(to, {recursive: true});
  for (const name of ['shotium.mjs', 'shotium.wasm']) {
    await copyFile(path.join(from, name), path.join(to, name));
    const {size} = await stat(path.join(to, name));
    say(`apps/wasm/dist/${name}: ${(size / 1048576).toFixed(1)} MiB`);
  }
}

async function main(): Promise<number> {
  if (!Number.isInteger(jobs) || jobs < 1) {
    say(pc.red(`--jobs takes a positive integer; got ${JSON.stringify(options.jobs)}`));
    return 2;
  }
  if (!(await prepareSdk())) return 1;
  if (!(await repackIcu())) return 1;
  if (!(await gnGen())) return 1;
  if (options.genOnly) return 0;

  await mkdir(path.dirname(log), {recursive: true});
  say(`ninja -C ${outDir} ${target} -j ${jobs}  (log: ${log})`);
  const code = await ninja();

  say(`log: ${log}`);
  say(`ninja exit: ${code === 0 ? pc.green('0') : pc.red(String(code))}`);
  say(formatClasses(await readFile(log, 'utf8'), {limit: 40}));
  if (code === 0 && target === 'shot:wasm') await stage();
  return code;
}

process.exitCode = await main();
