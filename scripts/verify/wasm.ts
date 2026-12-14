// Checks the WebAssembly engine through the package a host uses,
// apps/wasm/index.mjs, under this Node.
//
//   pnpm build:wasm                       # stages apps/wasm/dist
//   pnpm verify:wasm                      # compared with out/Shot's engine
//   pnpm verify:wasm --native <exe>       # ... or with another one
//   pnpm verify:wasm --skip-native        # the module on its own
//
// Where a native engine is available the same markup goes through both and
// the decoded pixels are compared. Everything a document needs is inside it,
// as data: URLs, so neither side reads a font or a file of its own.
//
// What must match exactly and what may differ by a little is stated per
// check. Shapes are drawn by the same portable Skia code on both sides.
// Text is not held to the native image: a native engine draws with the
// rendering settings of its platform, and the module has one setting
// everywhere; see shot_runtime.cc.

import assert from 'node:assert/strict';
import {existsSync, readFileSync} from 'node:fs';
import {mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

import {cac} from 'cac';
import {execa} from 'execa';
import pc from 'picocolors';

import {decodePng, measure, pixel, type Image} from '../lib/png.ts';
import {exeName, resolve} from '../lib/repo.ts';

const cli = cac('pnpm verify:wasm')
    .option('--native <exe>', 'engine to compare with', {default: `out/Shot/${exeName}`})
    .option('--skip-native', 'check the module on its own');
cli.command('', 'check the WebAssembly engine').action(() => {});
cli.help();
const {options} = cli.parse();
if (options.help) process.exit(0);

const packageEntry = resolve('apps/wasm/index.mjs');
if (!existsSync(resolve('apps/wasm/dist/shotium.wasm'))) {
  console.error(pc.red('no apps/wasm/dist/shotium.wasm; run pnpm build:wasm first'));
  process.exit(2);
}
const native = options.skipNative ? null : resolve(String(options.native));
if (native && !existsSync(native)) {
  console.error(pc.red(`no ${native}; build it or pass --skip-native`));
  process.exit(2);
}

const dataUrl = (mime: string, bytes: Uint8Array): string =>
    `data:${mime};base64,${Buffer.from(bytes).toString('base64')}`;
const ahem = readFileSync(resolve('shot/testdata/ahem.ttf'));
const checker = readFileSync(resolve('shot/testdata/checker.png'));
const gradient = readFileSync(resolve('shot/testdata/gradient.jpg'));

const shapes = `<!doctype html><body style="margin:0;background:#f4f1ea">
<div style="margin:16px;padding:14px;border-radius:14px;background:#fff;
            box-shadow:0 6px 18px rgba(41,49,81,.25)">
  <div style="height:36px;border-radius:8px;
              background:linear-gradient(90deg,#f6aa77,#f99282 40%,#7aa2f7)"></div>
  <div style="display:flex;gap:10px;margin-top:12px">
    <div style="width:60px;height:60px;border-radius:50%;background:#293151"></div>
    <div style="width:60px;height:60px;background:#27709a;opacity:.6;transform:rotate(8deg)"></div>
    <div style="width:60px;height:60px;border:6px dashed #c0392b;box-sizing:border-box"></div>
    <div style="flex:1;height:60px;background:radial-gradient(circle at 30% 40%,#ffda96,#302d58)"></div>
  </div>
</div>`;

const text = `<!doctype html><style>
@font-face { font-family: Ahem; src: url(${dataUrl('font/ttf', ahem)}); }
body { margin: 12px; font: 20px/1 Ahem; color: #293151; }
p { margin: 0 0 8px; }
</style><p>Xp xX pX</p><p style="font-size:40px;color:#c0392b">Xpp</p>`;

// A flex row: inline images would be spaced and aligned by a font's metrics,
// and the two engines do not have the same default font.
const images = (webp: Uint8Array): string => `<!doctype html><body style="margin:8px;background:#fff">
<div style="display:flex;gap:8px">
<img src="${dataUrl('image/png', checker)}" width="64" height="64">
<img src="${dataUrl('image/jpeg', gradient)}" width="64" height="64">
<img src="${dataUrl('image/webp', webp)}" width="64" height="64">
<img src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10'%3E%3Crect width='10' height='10' fill='%23293151'/%3E%3Ccircle cx='5' cy='5' r='3' fill='%23f6aa77'/%3E%3C/svg%3E" width="64" height="64">
</div>`;

const viewport = {width: 360, height: 180};
const results: {name: string; ok: boolean; note: string}[] = [];

function record(name: string, ok: boolean, note: string): void {
  results.push({name, ok, note});
  console.log(`${ok ? pc.green('ok  ') : pc.red('FAIL')} ${name}${note ? `  (${note})` : ''}`);
}

async function check(name: string, run: () => Promise<string>|string): Promise<void> {
  try {
    record(name, true, await run());
  } catch (error) {
    record(name, false, error instanceof Error ? error.message.split('\n')[0] : String(error));
  }
}

let scratch = '';
async function nativePng(html: string): Promise<Image> {
  const out = path.join(scratch, 'native.png');
  await execa(native!, [
    '--stdin', '--width', String(viewport.width), '--height', String(viewport.height), '-o', out,
  ], {input: html});
  return decodePng(await readFile(out));
}

// How far two images of the same markup are apart, as "moved/total, worst".
function distance(a: Image, b: Image): {moved: number; worst: number; note: string} {
  const result = measure(a, b);
  assert.equal(result.kind, 'diff', `sizes differ: ${JSON.stringify(result)}`);
  if (result.kind !== 'diff') throw new Error('unreachable');
  return {
    moved: result.moved,
    worst: result.worst,
    note: `${result.moved}/${result.total} px differ, worst ${result.worst}`,
  };
}

scratch = await mkdtemp(path.join(os.tmpdir(), 'shot-verify-wasm-'));
try {
  const started = performance.now();
  const {createShotium} = await import(pathToFileURL(packageEntry).href);
  const shotium = await createShotium();
  console.log(`engine started in ${(performance.now() - started).toFixed(0)} ms`);
  const shoot = (html: string, more: object = {}) =>
      shotium.screenshot(html, {viewport, ...more}) as {image: Uint8Array; missing: string[]};

  await check('shapes render', () => {
    const image = decodePng(Buffer.from(shoot(shapes).image));
    assert.deepEqual([image.width, image.height], [viewport.width, viewport.height]);
    assert.deepEqual(pixel(image, 2, 2).slice(0, 3), [0xf4, 0xf1, 0xea]);
    return `${image.width}x${image.height}`;
  });

  await check('two captures of one document are the same bytes', () => {
    const first = shoot(shapes).image;
    const second = shoot(shapes).image;
    assert.ok(Buffer.from(first).equals(Buffer.from(second)));
    return `${first.length} bytes`;
  });

  await check('jpeg and webp encode', () => {
    const jpeg = shoot(shapes, {type: 'jpeg'}).image;
    const webp = shoot(shapes, {type: 'webp'}).image;
    assert.deepEqual([...jpeg.slice(0, 3)], [0xff, 0xd8, 0xff]);
    assert.equal(Buffer.from(webp.slice(8, 12)).toString('latin1'), 'WEBP');
    return `jpeg ${jpeg.length}, webp ${webp.length} bytes`;
  });

  await check('a supplied resource is used and an absent one is reported', () => {
    shotium.addResource('http://verify.invalid/checker.png', checker);
    const html = `<body style="margin:0"><img src="http://verify.invalid/checker.png" width="40" height="40">
        <img src="http://verify.invalid/absent.png" width="40" height="40">`;
    const {image, missing} = shoot(html);
    shotium.clearResources();
    assert.deepEqual(missing, ['http://verify.invalid/absent.png']);
    // Something other than the white page was drawn where the image is.
    const decoded = decodePng(Buffer.from(image));
    let painted = 0;
    for (let y = 0; y < 40; y += 4) {
      for (let x = 0; x < 40; x += 4) {
        if (pixel(decoded, x, y).slice(0, 3).some((channel) => channel < 250)) painted++;
      }
    }
    assert.ok(painted > 10, `only ${painted} of 100 samples painted`);
    return `${painted}/100 samples painted`;
  });

  await check('text is drawn with a host font', () => {
    shotium.addFont(ahem);
    // Ahem's "X" is a filled em square: the first glyph covers this pixel.
    const image = decodePng(Buffer.from(shoot(
        '<body style="margin:0;font:40px/1 Ahem;color:#293151">X').image));
    assert.deepEqual(pixel(image, 20, 20).slice(0, 3), [0x29, 0x31, 0x51]);
    return 'Ahem';
  });

  if (native) {
    await check('shapes match the native engine exactly', async () => {
      const {moved, note} = distance(
          decodePng(Buffer.from(shoot(shapes).image)), await nativePng(shapes));
      assert.equal(moved, 0, note);
      return note;
    });

    await check('decoded images match the native engine', async () => {
      const webp = shoot(shapes, {type: 'webp', quality: 90}).image;
      const html = images(webp);
      const {moved, worst, note} = distance(
          decodePng(Buffer.from(shoot(html).image)), await nativePng(html));
      // The native decoders use SIMD where this one is scalar; a channel may
      // round the other way, and nothing more than that.
      assert.ok(worst <= 2, note);
      return moved ? note : 'exact';
    });

    await check('a web font lays out as the native engine does', async () => {
      const {worst, note} = distance(
          decodePng(Buffer.from(shoot(text).image)), await nativePng(text));
      // Ahem is squares on the pixel grid, so platform antialiasing cannot
      // tell the two apart; a difference here is a difference in layout.
      assert.ok(worst <= 2, note);
      return note;
    });
  } else {
    console.log(pc.yellow('skipped: the comparisons with a native engine'));
  }
} finally {
  await rm(scratch, {recursive: true, force: true});
}

const failed = results.filter((result) => !result.ok);
console.log(failed.length ? pc.red(`${failed.length} of ${results.length} failed`) :
                            pc.green(`${results.length} passed`));
process.exitCode = failed.length ? 1 : 0;
