// Checks the WebAssembly engine through the package a host uses,
// apps/wasm/index.mjs, under this Node.
//
//   pnpm build:wasm                       # stages apps/wasm/dist
//   pnpm verify:wasm                      # the module on its own
//   pnpm verify:wasm --fonts <dir>        # on Linux: and compared with out/Shot's
//   pnpm verify:wasm --fonts <dir> --native <exe>       # ... or another engine
//   pnpm verify:wasm --fonts <dir> --no-fixtures        # not the whole suite
//
// The module is held to the Linux engine and to no other: the same markup
// goes through both and the decoded pixels must be identical
// (apps/docs/wasm.md). --fonts names a directory of font files. The native
// engine is run with a fontconfig that lists only them, under the rules
// fontconfig ships, so both sides choose from and draw with the same files.
// The fixture comparison is every page in shot/testdata/demos, both Bilibili
// articles, a text sample and one of fallback by language. Off Linux there is
// no engine to compare with and those checks are skipped.

import assert from 'node:assert/strict';
import {existsSync, readdirSync, readFileSync, writeFileSync} from 'node:fs';
import {mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

import {cac} from 'cac';
import {execa} from 'execa';
import pc from 'picocolors';
import sharp from 'sharp';

import {decodePng, measure, pixel, type Image} from '../lib/png.ts';
import {resolve} from '../lib/repo.ts';

const cli = cac('pnpm verify:wasm')
    .option('--native <exe>', 'engine to compare with', {default: 'out/Shot/shotium'})
    .option('--no-fixtures', 'skip comparing every test page with the native engine')
    .option('--captures <n>', 'how long the long run is', {default: 1000})
    .option('--fonts <dir>', 'on Linux: compare with the native engine, given these font files and no others');
cli.command('', 'check the WebAssembly engine').action(() => {});
cli.help();
const {options} = cli.parse();
if (options.help) process.exit(0);

const packageEntry = resolve('apps/wasm/index.mjs');
if (!existsSync(resolve('apps/wasm/dist/shotium.wasm'))) {
  console.error(pc.red('no apps/wasm/dist/shotium.wasm; run pnpm build:wasm first'));
  process.exit(2);
}
const fontsDir = options.fonts ? resolve(String(options.fonts)) : '';
if (fontsDir && process.platform !== 'linux') {
  console.error(pc.red('--fonts compares with the Linux engine, which only runs on Linux'));
  process.exit(2);
}
const native = fontsDir ? resolve(String(options.native)) : null;
if (native && !existsSync(native)) {
  console.error(pc.red(`no ${native}; pass --native, or leave out --fonts to check the module on its own`));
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
let env: Record<string, string> = {};

// The font files in `dir`: the ones Chrome's generic families name first --
// Times New Roman is what an unknown family falls back to, and the module's
// default is the first font it is given -- then the rest in fontconfig's
// order, by name.
const FIRST = [
  'times.ttf', 'timesbd.ttf', 'timesi.ttf', 'timesbi.ttf',
  'arial.ttf', 'arialbd.ttf', 'ariali.ttf', 'arialbi.ttf',
  'cour.ttf', 'courbd.ttf', 'couri.ttf', 'courbi.ttf',
];
function fontFiles(dir: string): string[] {
  const rank = (file: string) => {
    const index = FIRST.indexOf(path.basename(file).toLowerCase());
    return index < 0 ? FIRST.length : index;
  };
  return readdirSync(dir, {recursive: true, encoding: 'utf8'})
      .filter((f) => /\.(ttf|ttc|otf)$/i.test(f)).map((f) => path.join(dir, f)).sort()
      .sort((a, b) => rank(a) - rank(b));
}

// The rules fontconfig ships and enables, without a distribution's or a
// desktop's own: LCD order is one of those, and changes glyph edges.
const RULES = [
  '10-hinting-slight', '10-yes-antialias', '30-metric-aliases', '45-generic', '45-latin', '49-sansserif',
  '60-generic', '60-latin', '65-nonlatin', '70-fonts-noto-cjk',
];

// How the native engine is run: with a fontconfig that lists only `dir`.
function nativeEnvironment(dir: string): Record<string, string> {
  const available = '/usr/share/fontconfig/conf.avail';
  const rules = RULES.map((name) => path.join(available, `${name}.conf`)).filter(existsSync);
  assert.ok(rules.length >= 8, `fontconfig's rules are not in ${available}; install fontconfig-config`);
  const config = path.join(scratch, 'fonts.conf');
  writeFileSync(config, '<?xml version="1.0"?>\n<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">\n' +
      `<fontconfig><dir>${dir}</dir><cachedir>${path.join(scratch, 'fc-cache')}</cachedir>` +
      `${rules.map((file) => `<include>${file}</include>`).join('')}</fontconfig>\n`);
  return {FONTCONFIG_FILE: config, LANG: 'C.UTF-8'};
}

// Text the page's own fonts cannot draw, by language, weight and slant.
const FALLBACK = `<!doctype html><meta charset="utf-8"><style>body{margin:8px;font:20px/1.5 Arial}p{margin:0}</style>` +
    ['', 'zh-CN', 'zh-TW', 'zh-HK', 'ja', 'ko', 'en'].map((lang) =>
        `<p lang="${lang}">直骨角次 かな 한글 <b>直骨角次 かな 한글</b> <i>直骨</i> <span style="font-family:serif">門直 A</span></p>`).join('') +
    '<p>😀 👩‍👩‍👧 1️⃣ ☺ ☺️ ❤ → ∑ ① <b>😀 ①</b> <span style="font-family:SimSun">宋体 A</span>' +
    ' <span style="font-family:SimHei">黑体 A</span> <span style="font-family:\'MS PGothic\'">ゴシック A</span></p>' +
    '<p style="text-rendering:geometricPrecision">Geometric precision 直骨</p>' +
    [100, 300, 500, 600, 900].map((weight) => `<span style="font-weight:${weight}">Weight ${weight} 直</span> `).join('');

// Every page through both engines; each must decode to the same pixels.
async function compareFixtures(exe: string): Promise<void> {
  const testdata = resolve('shot/testdata');
  const files = fontFiles(fontsDir);
  const fonts = files.map((f) => readFileSync(f));
  const {createShotium, systemFonts} = await import(pathToFileURL(packageEntry).href);
  const shotium = await createShotium({fonts});
  // The same files, declared and loaded only as pages use them.
  const lazy = await createShotium({fonts: await systemFonts({files})});

  const textSample = path.join(scratch, 'text.html');
  await writeFile(textSample, `<!doctype html><meta charset="utf-8"><style>body{margin:8px;color:#111}p{margin:0 0 6px;white-space:nowrap}</style>` +
      [12, 14, 16, 20, 28].map((px) => ['serif', 'sans-serif', 'monospace', '"Microsoft YaHei",sans-serif'].map((family) =>
          `<p style="font:${px}px ${family}">The quick brown fox jumps 0123 敏捷的棕色狐狸</p>`).join('')).join(''));
  const fallback = path.join(scratch, 'fallback.html');
  await writeFile(fallback, FALLBACK);
  const pages: {name: string; file: string; url: string; width: number; height: number; fullPage?: boolean; scale?: number}[] = [];
  for (const f of readdirSync(path.join(testdata, 'demos')).filter((f) => f.endsWith('.html')).sort()) {
    pages.push({name: `demos/${f}`, file: path.join(testdata, 'demos', f), url: `http://shot.test/demos/${f}`, width: 400, height: 200});
  }
  for (const id of ['1788403871415', '1788434008828']) {
    pages.push({name: `bilibili/${id}`, file: path.join(testdata, 'bilibili', `${id}.html`),
                url: `http://shot.test/bilibili/${id}.html`, width: 1440, height: 900, fullPage: true});
  }
  pages.push({name: 'text sample', file: textSample, url: 'http://shot.test/text.html', width: 900, height: 900});
  pages.push({name: 'fallback sample', file: fallback, url: 'http://shot.test/fallback.html', width: 900, height: 600});
  for (const scale of [1.5, 2]) {
    pages.push({name: `text sample x${scale}`, file: textSample, url: 'http://shot.test/text.html', width: 900, height: 900, scale});
    pages.push({name: `fallback sample x${scale}`, file: fallback, url: 'http://shot.test/fallback.html', width: 900, height: 600, scale});
  }

  const fromDisk = async (url: string): Promise<Response> => {
    const file = path.join(testdata, decodeURIComponent(new URL(url).pathname));
    return existsSync(file) ? new Response(readFileSync(file)) : new Response(null, {status: 404});
  };
  await check('every test page matches the native engine', async () => {
    const differing: string[] = [];
    const eager = new Map<string, Buffer>();
    for (const page of pages) {
      const out = path.join(scratch, 'fixture.png');
      await execa(exe, ['--file', page.file, '--width', String(page.width), '--height', String(page.height),
                        '-o', out, ...(page.fullPage ? ['--full-page'] : []), '--scale', String(page.scale ?? 1)], {env});
      const {image} = await shotium.render(readFileSync(page.file), {
        file: page.url, fetch: fromDisk, viewport: {width: page.width, height: page.height}, fullPage: !!page.fullPage, scale: page.scale ?? 1,
      });
      eager.set(page.name, Buffer.from(image));
      const result = measure(decodePng(await readFile(out)), decodePng(Buffer.from(image)));
      if (result.kind !== 'diff' || result.moved !== 0) {
        differing.push(`${page.name}: ${result.kind === 'diff' ? `${result.moved} px, worst ${result.worst}` : result.kind}`);
      }
    }
    // In the other order, so that an image which depended on what had been
    // loaded before it would show.
    for (const page of pages.toReversed()) {
      const {image, missingFonts} = await lazy.render(readFileSync(page.file), {
        file: page.url, fetch: fromDisk, viewport: {width: page.width, height: page.height}, fullPage: !!page.fullPage, scale: page.scale ?? 1,
      });
      if (missingFonts.length) differing.push(`${page.name}: could not load ${missingFonts.join(', ')}`);
      if (!Buffer.from(image).equals(eager.get(page.name)!)) differing.push(`${page.name}: fonts on demand`);
    }
    assert.deepEqual(differing, [], differing.join('; '));
    return `${pages.length} pages, ${fonts.length} font files, given and on demand; ` +
        `memory ${(shotium.memory / 1048576).toFixed(0)} and ${(lazy.memory / 1048576).toFixed(0)} MiB`;
  });

  // The options a capture can take, on one page with text, shadows, a
  // gradient and transforms. The lossy formats are compared decoded: the
  // encoders are the same code, so the pixels must be too.
  const card = path.join(testdata, 'demos', 'combination-stress.html');
  const cardUrl = 'http://shot.test/demos/combination-stress.html';
  const variants: {name: string; flags: string[]; options: Record<string, unknown>}[] = [
    {name: 'scale 2', flags: ['--scale', '2'], options: {scale: 2}},
    {name: 'jpeg', flags: ['--type', 'jpeg', '--quality', '80'], options: {type: 'jpeg', quality: 80}},
    {name: 'webp', flags: ['--type', 'webp', '--quality', '80'], options: {type: 'webp', quality: 80}},
    {name: 'selector', flags: ['--selector', '.card'], options: {selector: '.card'}},
    {name: 'omitBackground', flags: ['--omit-background'], options: {omitBackground: true}},
  ];
  await check('capture options match the native engine', async () => {
    const differing: string[] = [];
    for (const variant of variants) {
      const out = path.join(scratch, 'variant.img');
      await execa(exe, ['--file', card, '--width', '400', '--height', '200', '-o', out, ...variant.flags], {env});
      const {image} = await shotium.render(readFileSync(card), {
        file: cardUrl, fetch: fromDisk, viewport: {width: 400, height: 200}, ...variant.options,
      });
      const want = await decodeImage(await readFile(out));
      const got = await decodeImage(Buffer.from(image));
      const result = measure(want, got);
      const alpha = result.kind === 'diff' && !want.data.every((v, i) => i % 4 !== 3 || v === got.data[i]);
      if (result.kind !== 'diff' || result.moved !== 0 || alpha) {
        differing.push(`${variant.name}: ${result.kind === 'diff' ? `${result.moved} px${alpha ? ' and alpha' : ''}` : result.kind}`);
      }
    }
    assert.deepEqual(differing, [], differing.join('; '));
    return variants.map((variant) => variant.name).join(', ');
  });

  await check('tiles match the native engine', async () => {
    const article = path.join(testdata, 'bilibili', '1788403871415.html');
    const pattern = path.join(scratch, 'tile-{n}.png');
    await execa(exe, ['--file', article, '--width', '1440', '--height', '900', '--full-page',
                      '--tile-height', '8000', '-o', pattern], {env});
    const {tiles} = await shotium.renderTiles(readFileSync(article), {
      file: 'http://shot.test/bilibili/1788403871415.html', fetch: fromDisk,
      viewport: {width: 1440, height: 900}, fullPage: true, tile: {height: 8000},
    });
    let y = 0;
    for (const [index, tile] of tiles.entries()) {
      assert.deepEqual([tile.x, tile.y, tile.width], [0, y, 1440], `tile ${index + 1} region`);
      y += tile.height;
      const result = measure(decodePng(await readFile(pattern.replace('{n}', String(index + 1)))),
                             decodePng(Buffer.from(tile.image)));
      assert.ok(result.kind === 'diff' && result.moved === 0, `tile ${index + 1}: ${JSON.stringify(result)}`);
    }
    assert.ok(!existsSync(pattern.replace('{n}', String(tiles.length + 1))), 'the native engine wrote more tiles');
    return `${tiles.length} tiles, ${y} px`;
  });
}

// PNG through the repository's decoder; JPEG and WebP through sharp, which
// the scripts already depend on.
async function decodeImage(bytes: Buffer): Promise<Image> {
  if (bytes.subarray(1, 4).toString('latin1') === 'PNG') return decodePng(bytes);
  const {data, info} = await sharp(bytes).ensureAlpha().raw().toBuffer({resolveWithObject: true});
  return {width: info.width, height: info.height, data};
}
async function nativePng(html: string): Promise<Image> {
  const out = path.join(scratch, 'native.png');
  await execa(native!, [
    '--stdin', '--width', String(viewport.width), '--height', String(viewport.height), '-o', out,
  ], {input: html, env});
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
if (native) env = nativeEnvironment(fontsDir);
try {
  const started = performance.now();
  const {createShotium} = await import(pathToFileURL(packageEntry).href);
  const shotium = await createShotium({fonts: [ahem]});
  console.log(`engine started in ${(performance.now() - started).toFixed(0)} ms`);
  const shoot = (html: string, more: object = {}) =>
      shotium.screenshot(html, {viewport, ...more}) as {image: Uint8Array; missing: string[]};

  await check('an instance with no fonts refuses a capture, and stays usable', async () => {
    const {createShotium} = await import(pathToFileURL(packageEntry).href);
    const empty = await createShotium();
    assert.throws(() => empty.screenshot('<p>text</p>', {viewport}), /no fonts/);
    empty.addFont(ahem);
    assert.ok(empty.screenshot('<p style="font:20px Ahem">X</p>', {viewport}).image.length > 0);
    return 'refused, then rendered once given a font';
  });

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

  const roboto = readFileSync(resolve('apps/benchmark/fixtures/assets/Roboto-Regular.woff2'));

  await check('a WOFF2 font can be added, and later fonts take effect', async () => {
    const one = await createShotium({fonts: [ahem]});
    const html = '<body style="font:30px Roboto,Ahem">text';
    const before = one.screenshot(html, {viewport}).image;
    assert.equal(one.addFont(roboto), 1);
    const after = one.screenshot(html, {viewport}).image;
    assert.ok(!Buffer.from(before).equals(Buffer.from(after)), 'the font added second was not used');
    return 'Roboto';
  });

  await check('a declared web font is loaded for the characters it covers', async () => {
    const asked: string[] = [];
    const source = (family: string, unicodeRange: string, bytes: Uint8Array) =>
        ({family, unicodeRange, src: () => (asked.push(`${family} ${unicodeRange}`), bytes)});
    const one = await createShotium({fonts: [
      source('Other', 'U+0-FF', ahem), source('Roboto', 'U+0-7F', roboto), source('Roboto', 'U+400-4FF', roboto),
    ]});
    const named = await one.render('<body style="font:30px Roboto">text', {viewport});
    assert.deepEqual(named.missingFonts, []);
    assert.ok([...new Set(asked)].join() === 'Other U+0-FF,Roboto U+0-7F', `loaded ${asked.join(', ')}`);
    // (An instance always loads its default.) What the document itself would
    // get from the same rule:
    const own = await createShotium({fonts: [roboto]});
    const same = own.screenshot(`<style>@font-face{font-family:Roboto;src:url(${dataUrl('font/woff2', roboto)})}</style>` +
        '<body style="font:30px Roboto">text', {viewport});
    assert.ok(Buffer.from(named.image).equals(Buffer.from(same.image)), 'not the image @font-face gives');
    // Not named: the default font lacks the letter, and the engine falls
    // back on the file declared for it.
    const fallback = await one.render('<body style="font:30px serif">\u0416', {viewport});
    assert.ok(asked.includes('Roboto U+400-4FF'), 'the Cyrillic file was not loaded');
    assert.deepEqual(fallback.missingFonts, []);
    return asked.join(', ');
  });

  await check('a font that cannot be loaded is reported, and the page still renders', async () => {
    const one = await createShotium({fonts: [ahem, {family: 'Gone', src: () => { throw new Error('gone'); }}]});
    const {image, missingFonts} = await one.render('<body style="font:30px Gone,Ahem">X', {viewport});
    assert.deepEqual(missingFonts, ['Gone']);
    assert.ok(image.length > 0);
    return missingFonts.join();
  });

  await check('a pool renders at once what one engine renders in turn', async () => {
    const {createPool} = await import(pathToFileURL(packageEntry).href);
    const fonts = [ahem, {family: 'Roboto', src: () => roboto}];
    const pool = await createPool({size: 3, fonts});
    try {
      const one = await createShotium({fonts});
      const fetcher = async () => new Response(checker, {headers: {'content-type': 'image/png'}});
      const pages = Array.from({length: 12}, (_, i) =>
          `<body style="font:${20 + i}px Roboto">page ${i}<img src="http://verify.invalid/${i}.png">`);
      const pooled = await Promise.all(pages.map((html) => pool.render(html, {viewport, fetch: fetcher})));
      for (const [i, html] of pages.entries()) {
        const alone = await one.render(html, {viewport, fetch: fetcher});
        assert.deepEqual(pooled[i].missing, []);
        assert.ok(Buffer.from(pooled[i].image).equals(Buffer.from(alone.image)), `page ${i} differs`);
      }
      await assert.rejects(pool.render('<p>x', {viewport: {width: -1}}));
      await pool.render('<p>x', {viewport});
      return `${pages.length} pages on 3 engines`;
    } finally {
      await pool.close();
    }
  });

  await check('memory settles over a long run', async () => {
    const one = await createShotium({fonts: [ahem, roboto]});
    const shot = (i: number) => one.screenshot(
        `<title>${i}</title><style>.c${i}{color:#${(i * 7919 % 0xffffff).toString(16).padStart(6, '0')}}</style>` +
        `<body style="font:${12 + i % 30}px Roboto">${`<p class="c${i}">line ${i}</p>`.repeat(50)}` +
        `<img src="${dataUrl('image/png', checker)}">`, {viewport, fullPage: true});
    const count = Number(options.captures);
    for (let i = 0; i < count / 2; i++) shot(i);
    const half = one.memory;
    for (let i = count / 2; i < count; i++) shot(i);
    assert.ok(one.memory <= half * 1.1, `${half} bytes half way, ${one.memory} at the end`);
    return `${count} captures, ${(one.memory / 1048576).toFixed(0)} MiB`;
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
      const {moved, note} = distance(
          decodePng(Buffer.from(shoot(html).image)), await nativePng(html));
      assert.equal(moved, 0, note);
      return note;
    });

    await check('a web font renders as the native engine does', async () => {
      const {moved, note} = distance(
          decodePng(Buffer.from(shoot(text).image)), await nativePng(text));
      assert.equal(moved, 0, note);
      return note;
    });

    if (options.fixtures === false) {
      console.log(pc.yellow('skipped: the fixture comparison (--no-fixtures)'));
    } else {
      await compareFixtures(native);
    }
  } else {
    console.log(pc.yellow('skipped: the comparison with the Linux engine (--fonts, on Linux)'));
  }
} finally {
  await rm(scratch, {recursive: true, force: true});
}

const failed = results.filter((result) => !result.ok);
console.log(failed.length ? pc.red(`${failed.length} of ${results.length} failed`) :
                            pc.green(`${results.length} passed`));
process.exitCode = failed.length ? 1 : 0;
