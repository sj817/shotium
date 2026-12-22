// Installs @pixel.js/shotium-wasm the way a user does, in an empty project
// outside the repository, and renders with it: on one engine and through a
// pool, whose images must be the same bytes. What it catches is packaging --
// a file missing from the tarball, an entry point that resolves nowhere --
// since the rendering itself is verify:wasm's.
//
//   pnpm verify:wasm-package dist/npm/pixel.js-shotium-wasm-1.2.3.tgz
//   pnpm verify:wasm-package https://pkg.pr.new/@pixel.js/shotium-wasm@45

import {existsSync} from 'node:fs';
import {mkdtemp, rm, writeFile} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

import {cac} from 'cac';
import {execa} from 'execa';
import pc from 'picocolors';

import {resolve} from '../lib/repo.ts';

const program = `
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {createRequire} from 'node:module';
import {createPool, createShotium} from '@pixel.js/shotium-wasm';

const {name, version} = createRequire(import.meta.url)('@pixel.js/shotium-wasm/package.json');
const module = readFileSync(new URL(import.meta.resolve('@pixel.js/shotium-wasm/shotium.wasm')));
assert.equal(module.subarray(0, 4).toString('latin1'), '\\0asm');

const fonts = [readFileSync(process.argv[2])];
const html = '<body style="margin:0;background:#fff"><p style="margin:20px;font:40px Ahem;color:#06c">shotium</p>';
const options = {viewport: {width: 400, height: 120}};
const {image} = await (await createShotium({fonts})).render(html, options);
const png = Buffer.from(image);
assert.equal(png.subarray(0, 4).toString('hex'), '89504e47');
assert.deepEqual([png.readUInt32BE(16), png.readUInt32BE(20)], [400, 120]);

const pool = await createPool({size: 1, fonts});
const pooled = await pool.render(html, options);
await pool.close();
assert.ok(png.equals(Buffer.from(pooled.image)), 'the pool rendered something else');
console.log(name + '@' + version + ' renders: ' + png.length + ' bytes, the same from a pool');
`;

const cli = cac('pnpm verify:wasm-package');
cli.command('<package>', 'install a tarball or URL of the WebAssembly package and render with it')
    .action(async (spec: string) => {
      const file = resolve(spec);
      const dir = await mkdtemp(path.join(os.tmpdir(), 'shotium-wasm-install-'));
      try {
        await writeFile(path.join(dir, 'package.json'), '{"private":true}');
        await writeFile(path.join(dir, 'render.mjs'), program);
        await execa('npm', ['install', '--no-audit', '--no-fund', existsSync(file) ? file : spec], {cwd: dir, stdio: 'inherit'});
        await execa('node', ['render.mjs', resolve('shot/testdata/ahem.ttf')], {cwd: dir, stdio: 'inherit'});
        console.log(pc.green('ok'));
      } finally {
        await rm(dir, {recursive: true, force: true});
      }
    });
cli.help();
cli.parse();
