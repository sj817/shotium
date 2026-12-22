// Assembles @pixel.js/shotium-wasm, the one package with no platform: the
// same module runs in every browser and every Node.
//
//   pnpm package:wasm --dest dist/npm      # writes dist/npm/shotium-wasm
//
// apps/wasm/package.json is private at 0.0.0 so that nobody publishes the
// source directory by hand. The version is the main package's, as it is for
// the platform packages, so a release has one number and the bump commit has
// one file. The module is a build output (pnpm build:wasm, or wasm.yml's
// artifact) and must be in apps/wasm/dist.
//
// This writes a directory and runs no npm; the caller packs or publishes it.

import {copyFile, mkdir, readFile, rm, stat, writeFile} from 'node:fs/promises';
import path from 'node:path';

import {cac} from 'cac';

import {resolve} from '../lib/repo.ts';

type Manifest = {name: string; version: string; private?: boolean; files: string[]; [key: string]: unknown};

/** The manifest that ships: the source one, versioned and publishable. */
export function publishable(source: Manifest, version: string): Manifest {
  const {private: _private, ...manifest} = source;
  return {...manifest, version} as Manifest;
}

export async function assemble(source: string, dest: string, version: string, license: string): Promise<Manifest> {
  const manifest = publishable(JSON.parse(await readFile(path.join(source, 'package.json'), 'utf8')) as Manifest, version);
  const to = path.join(dest, 'shotium-wasm');
  await rm(to, {recursive: true, force: true});
  for (const file of [...manifest.files, 'README.md', 'README.zh.md']) {
    const from = path.join(source, file);
    const found = await stat(from).catch(() => null);
    if (!found?.isFile() || found.size === 0) {
      throw new Error(`${from} is missing or empty${file.startsWith('dist/') ? '; run pnpm build:wasm' : ''}`);
    }
    await mkdir(path.dirname(path.join(to, file)), {recursive: true});
    await copyFile(from, path.join(to, file));
  }
  await copyFile(license, path.join(to, 'LICENSE'));
  await writeFile(path.join(to, 'package.json'), JSON.stringify(manifest, null, 2) + '\n');
  return manifest;
}

if (process.argv[1] && path.resolve(process.argv[1]) === import.meta.filename) {
  const cli = cac('pnpm package:wasm');
  cli.command('', 'assemble the @pixel.js/shotium-wasm package directory')
      .option('--dest <dir>', 'where the shotium-wasm directory goes')
      .action(async (options: {dest?: string}) => {
        if (!options.dest) throw new Error('--dest is required');
        const {version} = JSON.parse(await readFile(resolve('apps/typescript/package.json'), 'utf8')) as {version: string};
        const manifest = await assemble(resolve('apps/wasm'), resolve(options.dest), version, resolve('LICENSE'));
        console.log(`${manifest.name}@${manifest.version}\n  ${resolve(options.dest, 'shotium-wasm')}`);
      });
  cli.help();
  cli.parse();
}
