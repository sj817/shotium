import assert from 'node:assert/strict';
import {mkdir, mkdtemp, readdir, readFile, rm, writeFile} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';

import {resolve} from '../lib/repo.ts';
import {assemble} from './wasm.ts';

test('the WebAssembly package takes the release version and ships what its manifest lists', async (t) => {
  const temporary = await mkdtemp(path.join(os.tmpdir(), 'shotium-wasm-package-'));
  t.after(() => rm(temporary, {recursive: true, force: true}));
  const source = path.join(temporary, 'source');
  const license = path.join(temporary, 'LICENSE');
  await mkdir(path.join(source, 'dist'), {recursive: true});
  const committed = JSON.parse(await readFile(resolve('apps/wasm/package.json'), 'utf8')) as {private?: boolean; files: string[]};
  assert.equal(committed.private, true, 'the source directory must not be publishable');
  await writeFile(path.join(source, 'package.json'), JSON.stringify(committed));
  await writeFile(license, 'license');
  for (const file of [...committed.files, 'README.md', 'README.zh.md']) {
    if (file !== 'dist/shotium.wasm') await writeFile(path.join(source, file), file);
  }

  await assert.rejects(assemble(source, temporary, '1.2.3', license), /shotium\.wasm is missing or empty; run pnpm build:wasm/);

  await writeFile(path.join(source, 'dist/shotium.wasm'), 'wasm');
  const manifest = await assemble(source, temporary, '1.2.3', license);
  assert.equal(manifest.name, '@pixel.js/shotium-wasm');
  assert.equal(manifest.version, '1.2.3');
  assert.ok(!('private' in manifest));
  const shipped = (await readdir(path.join(temporary, 'shotium-wasm'), {recursive: true, withFileTypes: true}))
      .filter((entry) => entry.isFile()).length;
  assert.equal(shipped, committed.files.length + 4);   // the manifest, two READMEs and the license
});
