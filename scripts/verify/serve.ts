// Exercises shotium --serve over its own protocol.
//
// The worker is the half of shotium that has no other test: the CLI path is
// covered by accept.ts comparing pixels against an oracle, but that says
// nothing about framing, about whether a second request on one process renders
// the same as the first, or about what happens when a request is refused.
//
// What it checks, in order:
//
//   1. two requests on one process produce byte-identical PNGs -- which is the
//      claim that made a resident worker possible in the first place, since
//      ShotRenderer used to overwrite its page without detaching the old one
//   2. the worker's PNG is byte-identical to the CLI's, so the two entry points
//      really do share one path
//   3. allowFileAccess actually gates subresources: the same document without it
//      must not come back the same, because the corpus loads fonts and bitmaps
//      over file:, and --allow-file-access moves what silence means without
//      overriding a request that states the field either way
//   4. the capture geometry -- fullPage, clip, selector, scale -- lands on the
//      exact pixels shot/testdata/features.html states it should
//   5. omitBackground really keeps the alpha channel, checked by decoding the
//      PNG rather than by comparing sizes
//   6. jpeg and webp come back as jpeg and webp
//   7. pixel changes, odd strip boundaries, blur padding and long HTML values
//      remain correct when one worker handles several requests
//   8. a malformed request, an impossible combination and a removed field are
//      answered and the stream survives them, rather than taking the worker down
//   9. closing stdin exits cleanly
//
//   pnpm verify:serve out/Shot/shotium.exe
//
// Relative paths are resolved against the repository root.

import {chmodSync, existsSync, mkdirSync, readFileSync, rmSync, rmdirSync, statSync, writeFileSync} from 'node:fs';
import path from 'node:path';
import {crc32} from 'node:zlib';

import {cac} from 'cac';
import {execa} from 'execa';
import sharp from 'sharp';

import {decodePng, pixel, pngChannels, pngSize, rgb, row, sameRgb} from '../lib/png.ts';
import {resolve} from '../lib/repo.ts';
import {Checks, sha256} from '../lib/report.ts';
import {ServeWorker} from '../lib/serve.ts';

// A document taller than blink paints from one scroll position (32767 CSS
// pixels): white all the way down, and a red strip as the last 10px, so that
// "did the bottom get painted" is one pixel read. A file rather than a data:
// URL, which the worker does not load.
const TALL_HEIGHT = 36000;

function fixture(name: string, contents: string): string {
  const file = resolve('shot/testdata/out', name);
  mkdirSync(path.dirname(file), {recursive: true});
  writeFileSync(file, contents);
  return file;
}

function noisyPixels(width: number, height: number): Buffer {
  const pixels = Buffer.alloc(width * height * 3);
  let value = 0x09f04823;
  for (let i = 0; i < pixels.length; ++i) {
    value ^= value << 13;
    value ^= value >>> 17;
    value ^= value << 5;
    pixels[i] = value & 255;
  }
  return pixels;
}

function tallDocument(): string {
  return fixture(
      'tall_check.html',
      `<body style='margin:0'><div style='height:${TALL_HEIGHT - 10}px;background:#fff'></div>` +
          `<div style='height:10px;background:#f00'></div></body>`);
}

const RED = [255, 0, 0], WHITE = [255, 255, 255], BLUE = [0x00, 0x66, 0xcc], GREEN = [0, 255, 0];
const size = (png: Buffer) => `(${pngSize(png).join(', ')})`;
const sizeIs = (png: Buffer, w: number, h: number) => pngSize(png)[0] === w && pngSize(png)[1] === h;

async function main(exeArg: string, opts: {corpus: string; features: string; width: number; height: number}): Promise<number> {
  const exe = resolve(exeArg);
  const corpus = resolve(opts.corpus);
  const features = resolve(opts.features);
  const checks = new Checks();
  const err = (h: {error?: string}) => h.error ?? '';

  // The CLI's answer, to compare the worker against.
  const cliPng = resolve('shot/testdata/out/shot_cli.png');
  mkdirSync(path.dirname(cliPng), {recursive: true});
  await execa(exe, ['--file', corpus, '--width', String(opts.width), '--height', String(opts.height), '--output', cliPng], {stdio: 'inherit'});
  const invalidCli = await execa(exe, ['--file', corpus, '--tile-height', '32001', '--output', cliPng], {reject: false});
  checks.check(invalidCli.exitCode === 2 && invalidCli.stderr.includes('1 to 32000'),
               'the CLI rejects tile heights above the paint limit', invalidCli.stderr.trim());
  const cliDigest = sha256(readFileSync(cliPng));
  console.log(`\nCLI     sha256 ${cliDigest.slice(0, 32)}`);

  const proc = new ServeWorker(exe);
  const request = {file: corpus, width: opts.width, height: opts.height, allowFileAccess: true};
  const ask = (extra: Record<string, unknown>, base: Record<string, unknown> = request) => proc.ask({...base, ...extra});

  checks.section('two requests on one process');
  const digests: string[] = [];
  for (let i = 0; i < 2; i++) {
    const [header, payload] = await ask({});
    checks.check(header.ok === true, `request ${i + 1} succeeded`, err(header));
    checks.check(payload.length === header.bytes, `request ${i + 1} payload length matches header`, `${payload.length} vs ${header.bytes}`);
    digests.push(sha256(payload));
    console.log(`        sha256 ${digests[i].slice(0, 32)}`);
  }
  checks.check(digests[0] === digests[1], 'the second render is byte-identical to the first');
  checks.check(digests[0] === cliDigest, "the worker's PNG is byte-identical to the CLI's");

  checks.section('allowFileAccess actually gates subresources');
  const {allowFileAccess: _dropped, ...deniedRequest} = request;
  void _dropped;
  proc.send(deniedRequest);
  let [header, payload] = await proc.recv();
  checks.check(header.ok === true, 'request without file access still renders', err(header));
  const denied = sha256(payload);
  checks.check(denied !== digests[0], 'and renders differently, because fonts and images were refused');

  // The same question asked of a worker started with --allow-file-access.
  // The point of the flag is that the answer to silence belongs to whoever
  // launched the process rather than to whoever sends the request, so both
  // halves matter: silence now means yes, and an explicit no is still obeyed.
  checks.section('--allow-file-access moves the default, not the decision');
  const permissive = new ServeWorker(exe, ['--allow-file-access']);
  // Send all three before reading. A loading document pumps a nested loop,
  // but a later frame must wait for the entire response to the earlier one.
  permissive.send(deniedRequest);
  permissive.send({...deniedRequest, width: 'invalid'});
  permissive.send({...deniedRequest, allowFileAccess: false});
  [header, payload] = await permissive.recv();
  checks.check(header.ok === true, 'a silent request renders on a permissive worker', err(header));
  checks.check(sha256(payload) === digests[0], 'and matches the render that asked for file access');
  [header, payload] = await permissive.recv();
  checks.check(header.ok === false && err(header).includes('width') && payload.length === 0,
               'the pipelined width error arrives second with an empty payload', err(header));
  [header, payload] = await permissive.recv();
  checks.check(header.ok === true, 'an explicit allowFileAccess:false still renders', err(header));
  checks.check(sha256(payload) === denied, 'and matches the refused render, so the request still wins');
  await permissive.close(30_000);

  checks.section('cached data URI images survive repeated captures');
  // These opaque 16x16 red PNG and green lossless WebP images stay in Blink's
  // data URI cache after the page is collected. A large capture exercises
  // encoded-data release; alternating whole images and tiles must still be
  // able to decode both resources on later captures in this same worker.
  const cachedImages = fixture('cached_data_images.html',
      '<!doctype html><style>html,body{margin:0;background:#fff}' +
      'body{width:400px;height:12000px}' +
      'img{position:absolute;top:16px;width:64px;height:64px;image-rendering:pixelated}</style>' +
      '<img style="left:16px" src="data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAYAAAAf8/9hAAAAK0lEQVR4AaXBAQEAAAiDMKR/5xuC7QYjkEgiiSSSSCKJJJJIIokkkkgiiR5YbQIeTyCVoAAAAABJRU5ErkJggg==">' +
      '<img style="left:96px" src="data:image/webp;base64,UklGRhwAAABXRUJQVlA4TA8AAAAvD8ADAAfQ/4j+ByKi/wEA">');
  const cachedRequest = {file: cachedImages, width: 400, height: 200, fullPage: true};
  for (let i = 0; i < 4; i++) {
    if (i % 2) {
      proc.send({...cachedRequest, tile: {height: 2000}});
      const result = await proc.recvTiles();
      header = result[0];
      payload = result[1][0] ?? Buffer.alloc(0);
    } else {
      [header, payload] = await proc.ask(cachedRequest);
    }
    checks.check(header.ok === true, `cached-image capture ${i + 1} renders`, err(header));
    if (header.ok === true && payload.length > 0) {
      const image = decodePng(payload);
      const png = rgb(image, 32, 32), webp = rgb(image, 112, 32);
      checks.check(sameRgb(png, RED), `capture ${i + 1} keeps the cached PNG`, `(${png.join(', ')})`);
      checks.check(sameRgb(webp, GREEN), `capture ${i + 1} keeps the cached WebP`, `(${webp.join(', ')})`);
    }
  }

  // features.html states its own geometry, so these are exact.
  checks.section('unicode-range subsetting');
  // Ahem draws B (U+0042) as a square. Include gaps, out-of-order lists
  // and overlaps. Keep space coverage identical to the matching control:
  // the primary font's metrics affect the baseline even for a single B.
  {
    const render = async (ranges: string) => {
      const file = fixture(`subset-${process.pid}.html`,
          '<!doctype html><style>@font-face{font-family:subset;src:url(../ahem.ttf);' +
          `unicode-range:${ranges}}body{margin:0;font:72px/1.2 subset,sans-serif}</style>B`);
      try {
        const [reply, png] = await proc.ask({file, width: 108, height: 96, allowFileAccess: true});
        if (!reply.ok) throw new Error(err(reply));
        return Buffer.from(decodePng(png).data);
      } finally {
        rmSync(file, {force: true});
      }
    };
    const present = await render('U+42');
    const absent = await render('U+41');
    const withSpace = await render('U+20-42');
    checks.check(!present.equals(absent), 'the test font differs from the fallback');
    for (const [ranges, expected] of [
      ['U+42,U+44', present], ['U+41,U+43', absent],
      ['U+41-42,U+244', present], ['U+41,U+242', absent],
      ['U+44,U+40-42,U+41-43', present], ['U+43,U+40-41', absent],
      ['U+41,U+43-4FF', absent], ['U+21,U+42-4FF', present],
      ['U+20,U+42-4FF', withSpace],
    ] as const) {
      checks.check((await render(ranges)).equals(expected), `font selection preserves ${ranges}`);
    }
  }

  checks.section('capture geometry');
  const geometry = {file: features, width: 400, height: 300, allowFileAccess: true};
  [header, payload] = await ask({}, geometry);
  checks.check(header.ok === true, 'the feature page renders', err(header));
  checks.check(sizeIs(payload, 400, 300), 'the viewport shot is 400x300', size(payload));

  let full: Buffer;
  [header, full] = await ask({fullPage: true}, geometry);
  checks.check(header.ok === true, 'fullPage renders', err(header));
  checks.check(sizeIs(full, 400, 2000), 'fullPage reaches the bottom of a 2000px document', size(full));

  let clipped: Buffer;
  [header, clipped] = await ask({clip: {x: 40, y: 60, width: 200, height: 120}}, geometry);
  checks.check(header.ok === true, 'clip renders', err(header));
  checks.check(sizeIs(clipped, 200, 120), 'clip is exactly 200x120', size(clipped));

  let selected: Buffer;
  [header, selected] = await ask({selector: '#box'}, geometry);
  checks.check(header.ok === true, 'selector renders', err(header));
  checks.check(sizeIs(selected, 200, 120), 'the selected element is exactly 200x120', size(selected));

  checks.section('ordinary output paths stay literal');
  const literalPath = resolve(`shot/testdata/out/literal-{n}-${process.pid}.png`);
  const expandedPath = literalPath.replace('{n}', '1');
  for (const candidate of [literalPath, expandedPath]) rmSync(candidate, {force: true});
  [header, payload] = await ask({path: literalPath}, geometry);
  checks.check(header.ok === true, 'an ordinary path containing {n} renders', err(header));
  checks.check(header.path === literalPath && existsSync(literalPath) && !existsSync(expandedPath) && payload.length === 0,
               'and reports and writes the literal path only', String(header.path));
  rmSync(literalPath, {force: true});

  if (process.platform !== 'win32') {
    const modePath = resolve(`shot/testdata/out/mode-${process.pid}.png`);
    writeFileSync(modePath, 'old screenshot');
    chmodSync(modePath, 0o640);
    [header] = await ask({path: modePath}, geometry);
    checks.check(header.ok === true, 'an existing POSIX output is replaced', err(header));
    const mode = statSync(modePath).mode & 0o777;
    checks.check(mode === 0o640, 'without changing its permission bits', '0o' + mode.toString(8));
    rmSync(modePath, {force: true});
  }

  checks.section('a document taller than one paint reaches its bottom');
  const tall = {file: tallDocument(), width: 400, height: 300};
  let banded: Buffer;
  [header, banded] = await ask({fullPage: true, scale: 0.25}, tall);
  checks.check(header.ok === true, 'fullPage renders a 36000px page', err(header));
  checks.check(sizeIs(banded, 100, TALL_HEIGHT / 4), 'as one image of the whole height', size(banded));
  {
    const image = decodePng(banded);
    const bottom = rgb(image, 50, TALL_HEIGHT / 4 - 2);
    checks.check(sameRgb(bottom, RED), 'and the last rows are painted, not left blank', `(${bottom.join(', ')})`);
    const above = rgb(image, 50, Math.floor(32767 / 4) - 2);
    checks.check(sameRgb(above, WHITE), 'with the rows either side of the paint limit intact', `(${above.join(', ')})`);
  }
  [header] = await ask({fullPage: true, expandViewport: true, scale: 0.25}, tall);
  checks.check(header.ok === false && err(header).includes('larger than 32767'),
               'explicit expansion rejects a viewport beyond the engine limit', err(header));

  checks.section('tiles');
  proc.send({...tall, fullPage: true, tile: {height: 8000}});
  let tiles: Buffer[];
  [header, tiles] = await proc.recvTiles();
  checks.check(header.ok === true, 'a tiles request renders', err(header));
  const listed = header.tiles ?? [];
  checks.check(listed.length === 5 && tiles.length === 5, '36000px in 8000px tiles is five tiles', `${listed.length} listed, ${tiles.length} frames`);
  checks.check(listed.map((t) => t.y).join() === '0,8000,16000,24000,32000', 'stacked top to bottom', `[${listed.map((t) => t.y).join(', ')}]`);
  checks.check(listed.map((t) => t.height).join() === '8000,8000,8000,8000,4000', 'the last tile being what was left', `[${listed.map((t) => t.height).join(', ')}]`);
  const sizes = tiles.map((t) => pngSize(t));
  checks.check(sizes.map((s) => s.join('x')).join() === '400x8000,400x8000,400x8000,400x8000,400x4000',
               "and each frame is a PNG of its tile's size", sizes.map((s) => `(${s.join(', ')})`).join(', '));
  checks.check(tiles.every((t, i) => t.length === listed[i]?.bytes), 'whose lengths match the header');
  {
    const last = decodePng(tiles[tiles.length - 1]);
    const bottom = rgb(last, 200, 3998);
    checks.check(sameRgb(bottom, RED), 'the last tile ends in the red strip', `(${bottom.join(', ')})`);
  }

  proc.send({...tall, fullPage: true, tile: {height: 8000}, path: 'tiles.png'});
  [header] = await proc.recvTiles();
  checks.check(header.ok === false && err(header).includes('{n}'), 'a tiles path without {n} is refused by name', err(header));
  [header, payload] = await ask({}, geometry);
  checks.check(header.ok === true && sizeIs(payload, 400, 300), 'and the stream is still in step afterwards');
  checks.check(selected.equals(clipped), 'selector and clip found the same box, to the byte');

  checks.section("fractional tiles share the whole image's device grid");
  const fractionalPath = fixture(
      'fractional_tiles.html',
      '<style>html,body{margin:0;width:20px}body{height:1001px;' +
          'background:repeating-linear-gradient(to bottom,#123456 0 1px,#abcdef 1px 2px)}</style>');
  const fractional = {file: fractionalPath, width: 20, height: 100, allowFileAccess: true, fullPage: true, scale: 1.5};
  let fractionalWhole: Buffer;
  [header, fractionalWhole] = await ask({}, fractional);
  checks.check(header.ok === true, 'the fractional whole image renders', err(header));
  proc.send({...fractional, tile: {height: 333}});
  let fractionalTiles: Buffer[];
  [header, fractionalTiles] = await proc.recvTiles();
  checks.check(header.ok === true, 'the fractional tiles render', err(header));
  {
    const whole = decodePng(fractionalWhole);
    const wholeChannels = pngChannels(fractionalWhole);
    const images = fractionalTiles.map((t) => decodePng(t));
    const heights = images.map((i) => i.height);
    checks.check(heights.reduce((a, b) => a + b, 0) === whole.height, 'their heights add up to the whole image', `[${heights.join(', ')}] vs ${whole.height}`);
    let y = 0, same = true;
    for (const [i, image] of images.entries()) {
      if (image.width !== whole.width || pngChannels(fractionalTiles[i]) !== wholeChannels) same = false;
      for (let r = 0; r < image.height && same; r++, y++) {
        if (!row(image, r).equals(row(whole, y))) same = false;
      }
    }
    checks.check(same && y === whole.height, 'and concatenating them reproduces every whole-image pixel');
  }

  checks.section('scrolled capture windows do not repeat viewport content');
  const fixedPath = fixture(
      'fixed_clip_window.html',
      '<style>html,body{margin:0;width:100px}body{height:34000px;background:#06c}' +
          '.fixed{position:fixed;inset:0 0 auto;height:20px;background:#f00}</style><div class=fixed></div>');
  const fixed = {file: fixedPath, width: 100, height: 720, allowFileAccess: true, scale: 0.25};
  let shortClip: Buffer, longClip: Buffer;
  [header, shortClip] = await ask({clip: {x: 0, y: 1000, width: 100, height: 100}}, fixed);
  checks.check(header.ok === true, 'the short offset clip renders', err(header));
  [header, longClip] = await ask({clip: {x: 0, y: 1000, width: 100, height: 32000}}, fixed);
  checks.check(header.ok === true, 'the windowed offset clip renders', err(header));
  checks.check(sameRgb(rgb(decodePng(shortClip), 12, 2), BLUE) && sameRgb(rgb(decodePng(longClip), 12, 2), BLUE),
               'the same document rows stay clear of the fixed header');

  const stickyPage = (name: string, before: number, sticky: string, after: number) => fixture(
      name,
      `<style>html,body{margin:0;width:100px}body{background:#06c}.before{height:${before}px}` +
          `.sticky{position:sticky;${sticky};height:20px;background:#0f0}.after{height:${after}px}</style>` +
          '<div class=before></div><div class=sticky></div><div class=after></div>');
  const topStickyPath = stickyPage('top_sticky_window.html', 31990, 'top:0', 3990);
  const insetStickyPath = stickyPage('inset_sticky_window.html', 31990, 'top:10px', 3990);
  const bottomStickyPath = stickyPage('bottom_sticky_window.html', 33000, 'bottom:0', 2980);

  const stickyRows = async (file: string): Promise<[number[], number[]]> => {
    const [h, image] = await ask({file, width: 100, height: 720, allowFileAccess: true, fullPage: true, scale: 0.25}, {});
    checks.check(h.ok === true, `${path.basename(file)} renders`, err(h));
    const decoded = decodePng(image);
    const painted: number[] = [], green: number[] = [];
    for (let y = 0; y < decoded.height; y++) {
      const colour = rgb(decoded, 12, y);
      if (!sameRgb(colour, BLUE)) painted.push(y);
      if (sameRgb(colour, GREEN)) green.push(y);
    }
    return [painted, green];
  };
  const range = (a: number, b: number) => Array.from({length: b - a}, (_, i) => a + i).join();
  const [topPainted, topGreen] = await stickyRows(topStickyPath);
  const [insetPainted, insetGreen] = await stickyRows(insetStickyPath);
  const [, bottomGreen] = await stickyRows(bottomStickyPath);
  checks.check(topPainted.join() === range(7997, 8003) && topGreen.join() === range(7998, 8002),
               'a top-sticky box crossing the seam keeps exactly its flow rows', `painted [${topPainted.join(', ')}], solid [${topGreen.join(', ')}]`);
  checks.check(insetPainted.join() === range(7997, 8003) && insetGreen.join() === range(7998, 8002),
               'a sticky inset does not hide the suffix beyond the seam', `painted [${insetPainted.join(', ')}], solid [${insetGreen.join(', ')}]`);
  checks.check(bottomGreen.length === 5 && bottomGreen.join() === range(175, 180),
               'a bottom-sticky box is kept in only the requested viewport', `[${bottomGreen.join(', ')}]`);

  checks.section('tile files commit as one result');
  const atomicDir = resolve('shot/testdata/out/atomic_tiles');
  mkdirSync(atomicDir, {recursive: true});
  const firstTile = path.join(atomicDir, 'tile-1.png');
  const blockedTile = path.join(atomicDir, 'tile-2.png');
  const sentinel = Buffer.from('the old first tile');
  writeFileSync(firstTile, sentinel);
  if (existsSync(blockedTile) && statSync(blockedTile).isFile()) rmSync(blockedTile);
  mkdirSync(blockedTile, {recursive: true});
  proc.send({...fractional, scale: 1, tile: {height: 600}, path: path.join(atomicDir, 'tile-{n}.png')});
  [header] = await proc.recvTiles();
  checks.check(header.ok === false, 'a tile set reports a failed final commit');
  checks.check(readFileSync(firstTile).equals(sentinel), 'and rolls an earlier destination back to its old bytes');
  rmdirSync(blockedTile);

  if (process.platform !== 'win32') {
    const modeTemplate = path.join(atomicDir, 'mode-{n}.png');
    const modeTile = modeTemplate.replace('{n}', '1');
    writeFileSync(modeTile, 'old tile');
    chmodSync(modeTile, 0o640);
    proc.send({...fractional, scale: 1, tile: {height: 600}, path: modeTemplate});
    let modeTiles: Buffer[];
    [header, modeTiles] = await proc.recvTiles();
    checks.check(header.ok === true && modeTiles.every((t) => t.length === 0), 'an existing POSIX tile is replaced', err(header));
    const mode = statSync(modeTile).mode & 0o777;
    checks.check(mode === 0o640, "without changing the tile's permission bits", '0o' + mode.toString(8));
    for (const tile of header.tiles ?? []) {
      if (tile.path && existsSync(tile.path)) rmSync(tile.path);
    }
  }

  {
    const image = decodePng(clipped);
    const corner = pixel(image, 0, 0);
    checks.check(sameRgb(corner, [0xcc, 0x00, 0x00]), 'and the box really is #cc0000', `(${corner.join(', ')})`);
  }

  checks.section('selectors beyond the viewport');
  const oversizedGeometry = {file: path.join(path.dirname(features), 'selector_oversized.html'), width: 400, height: 300, allowFileAccess: true};
  let oversized: Buffer;
  [header, oversized] = await ask({selector: '#oversized', expandViewport: false}, oversizedGeometry);
  checks.check(header.ok === true, 'an oversized selector renders', err(header));
  checks.check(sizeIs(oversized, 800, 600), "and uses the element's full 800x600 box", size(oversized));
  {
    const image = decodePng(oversized);
    checks.check(sameRgb(rgb(image, 100, 100), [0x00, 0xcc, 0x00]), 'content inside the original viewport is present', `(${pixel(image, 100, 100).join(', ')})`);
    checks.check(sameRgb(rgb(image, 300, 100), [0xcc, 0x00, 0x00]), 'and 50vw stayed 200px instead of reflowing to 400px', `(${pixel(image, 300, 100).join(', ')})`);
  }
  [header, oversized] = await ask({selector: '#oversized'}, oversizedGeometry);
  checks.check(header.ok === true && sizeIs(oversized, 800, 600) &&
                   sameRgb(rgb(decodePng(oversized), 300, 100), [0x00, 0xcc, 0x00]),
               'default selector capture expands the layout viewport', err(header));

  const centeredGeometry = {file: path.join(path.dirname(features), 'selector_centered.html'), width: 400, height: 300, allowFileAccess: true};
  let centered: Buffer;
  [header, centered] = await ask({selector: '#centered'}, centeredGeometry);
  checks.check(header.ok === true, 'a centered selector larger than the viewport renders', err(header));
  checks.check(sizeIs(centered, 800, 600), 'and negative initial bounds settle to the full 800x600 box', size(centered));
  {
    const image = decodePng(centered);
    checks.check(sameRgb(rgb(image, 0, 0), BLUE) && sameRgb(rgb(image, 799, 599), BLUE), 'and both far corners were painted',
                 `(${pixel(image, 0, 0).join(', ')}) / (${pixel(image, 799, 599).join(', ')})`);
  }

  checks.section('fixed backgrounds use the captured region as viewport by default');
  const fixedBackground = fixture(
      'fixed_background_expand.html',
      '<style>html,body{margin:0}body{width:200px;transform:scale(2);transform-origin:0 0;' +
      'background:linear-gradient(#f00,#f00) fixed;background-size:cover}' +
      '#container{height:450px}</style><div id="container"></div>');
  const fixedGeometry = {file: fixedBackground, width: 400, height: 300, allowFileAccess: true};
  let fixedDefault: Buffer;
  [header, fixedDefault] = await ask({selector: '#container'}, fixedGeometry);
  checks.check(header.ok === true && sizeIs(fixedDefault, 400, 900), 'default selector capture keeps the full element', err(header));
  checks.check(sameRgb(rgb(decodePng(fixedDefault), 10, 700), RED), 'fixed background covers the selected element by default');
  let fixedOriginal: Buffer;
  [header, fixedOriginal] = await ask({selector: '#container', expandViewport: false}, fixedGeometry);
  checks.check(header.ok === true && sizeIs(fixedOriginal, 400, 900) &&
                   sameRgb(rgb(decodePng(fixedOriginal), 10, 700), WHITE),
               'expandViewport=false preserves the original viewport', err(header));
  let fixedExpanded: Buffer;
  [header, fixedExpanded] = await ask({selector: '#container', expandViewport: true}, fixedGeometry);
  checks.check(header.ok === true && fixedExpanded.equals(fixedDefault),
               'explicit expansion matches the default selector capture', err(header));
  const fixedFullPage = fixture(
      'fixed_background_full_page.html',
      '<style>html,body{margin:0}body{background:linear-gradient(#f00,#f00) fixed;' +
      'background-size:cover}#container{height:900px}</style><div id="container"></div>');
  [header, payload] = await ask(
      {file: fixedFullPage, fullPage: true},
      {width: 400, height: 300, allowFileAccess: true});
  checks.check(header.ok === true && sizeIs(payload, 400, 900) &&
                   sameRgb(rgb(decodePng(payload), 10, 700), RED),
               'default fullPage capture also covers the document', err(header));
  [header, payload] = await ask(
      {file: fixedFullPage, clip: {x: 0, y: 0, width: 400, height: 900}},
      {width: 400, height: 300, allowFileAccess: true});
  checks.check(header.ok === true && sizeIs(payload, 400, 900) &&
                   sameRgb(rgb(decodePng(payload), 10, 700), RED),
               'default clip capture also expands the viewport', err(header));
  const fixedCli = resolve('shot/testdata/out/fixed_background_expand.png');
  await execa(exe, ['--file', fixedBackground, '--width', '400', '--height', '300', '--selector', '#container', '--output', fixedCli]);
  checks.check(readFileSync(fixedCli).equals(fixedDefault), 'the CLI and worker agree on default expansion');
  await execa(exe, ['--file', fixedBackground, '--width', '400', '--height', '300', '--selector', '#container', '--no-expand-viewport', '--output', fixedCli]);
  checks.check(readFileSync(fixedCli).equals(fixedOriginal), 'the CLI and worker agree on disabled expansion');
  rmSync(fixedCli, {force: true});
  const growingPage = fixture(
      'viewport_growth_fallback.html',
      '<style>html,body{margin:0}#container{height:calc(100vh + 100px);background:red}</style>' +
      '<div id="container"></div>');
  const growingGeometry = {file: growingPage, width: 400, height: 300, allowFileAccess: true};
  let growingFallback: Buffer;
  [header, growingFallback] = await ask({fullPage: true}, growingGeometry);
  checks.check(header.ok === true, 'automatic expansion handles a viewport-dependent document', err(header));
  let growingOriginal: Buffer;
  [header, growingOriginal] = await ask({fullPage: true, expandViewport: false}, growingGeometry);
  checks.check(header.ok === true && growingFallback.equals(growingOriginal),
               'and falls back to the original viewport when layout keeps growing', err(header));
  [header] = await ask({fullPage: true, expandViewport: true}, growingGeometry);
  checks.check(header.ok === false && err(header).includes('did not settle'),
               'explicit expansion reports a non-converging layout', err(header));

  let scaled: Buffer;
  [header, scaled] = await ask({scale: 2}, geometry);
  checks.check(header.ok === true, 'scale 2 renders', err(header));
  checks.check(sizeIs(scaled, 800, 600), 'scale 2 doubles the pixels, not the layout', size(scaled));

  checks.section('system colors in isolated SVG documents');
  // Compare against the platform's own system colors instead of assuming a
  // particular light or dark palette. Switch schemes in one worker and back.
  const palettes: Buffer[] = [];
  for (const scheme of ['light', 'dark', 'light']) {
    const svg = `<svg xmlns="http://www.w3.org/2000/svg" width="32" height="16" style="color-scheme:${scheme};color:CanvasText">` +
        '<rect width="16" height="16" fill="Canvas"/><rect x="16" width="16" height="16" fill="currentColor"/></svg>';
    const file = fixture('shot-system-colors.html',
        `<!doctype html><style>body{margin:0;color-scheme:${scheme}}div{height:16px;width:16px;float:left}</style>` +
        '<div style="background:Canvas"></div><div style="background:CanvasText"></div>' +
        `<img style="display:block" src="data:image/svg+xml;base64,${Buffer.from(svg).toString('base64')}">`);
    const [h, png] = await ask({file, width: 64, height: 16});
    checks.check(h.ok === true, `render ${scheme} HTML and SVG colors`, err(h));
    if (h.ok) {
      const image = decodePng(png);
      checks.check(!sameRgb(rgb(image, 8, 8), rgb(image, 24, 8)) &&
                   sameRgb(rgb(image, 8, 8), rgb(image, 40, 8)) &&
                   sameRgb(rgb(image, 24, 8), rgb(image, 56, 8)),
                   `the ${scheme} SVG matches the HTML canvas and text colors`);
      palettes.push(png);
    }
  }
  checks.check(palettes.length === 3 && palettes[0]!.equals(palettes[2]!),
               'returning to light colors reproduces the original image');

  checks.section('omitBackground keeps the alpha channel');
  let opaque: Buffer;
  [header, opaque] = await ask({}, geometry);
  {
    const channels = pngChannels(opaque);
    const corner = rgb(decodePng(opaque), 399, 299);
    // Three channels, not four: the encoder drops an alpha channel that is
    // opaque everywhere, so "no alpha channel at all" is the stronger form of
    // what this is asserting.
    checks.check(channels === 3, 'without it the PNG has no alpha channel', `${channels} channels`);
    checks.check(sameRgb(corner, WHITE), 'and the page sits on white', `(${corner.join(', ')})`);
  }
  let transparent: Buffer;
  [header, transparent] = await ask({omitBackground: true}, geometry);
  checks.check(header.ok === true, 'omitBackground renders', err(header));
  {
    const channels = pngChannels(transparent);
    const image = decodePng(transparent);
    const corner = pixel(image, 399, 299);
    checks.check(channels === 4, 'with it the PNG keeps its alpha channel', `${channels} channels`);
    checks.check(corner[3] === 0, 'and the uncovered corner is transparent', `(${corner.join(', ')})`);
    checks.check(sameRgb(rgb(image, 100, 100), [0xcc, 0x00, 0x00]), 'and the painted box is still there', `(${pixel(image, 100, 100).join(', ')})`);
  }

  checks.section('the other encoders');
  let jpeg: Buffer;
  [header, jpeg] = await ask({type: 'jpeg', quality: 90}, geometry);
  checks.check(header.ok === true, 'jpeg renders', err(header));
  checks.check(jpeg.subarray(0, 3).equals(Buffer.from('ffd8ff', 'hex')), 'and is a JPEG', jpeg.subarray(0, 3).toString('hex'));
  let webp: Buffer;
  [header, webp] = await ask({type: 'webp', quality: 90}, geometry);
  checks.check(header.ok === true, 'webp renders', err(header));
  checks.check(webp.subarray(0, 4).toString() === 'RIFF' && webp.subarray(8, 12).toString() === 'WEBP', 'and is a WebP', webp.subarray(0, 12).toString('hex'));

  // A half-covered final column contributes less to the chroma average
  // even when the encoder discards alpha on the way to opaque WebP.
  const edge = {
    file: fixture(`coverage-${process.pid}.html`, '<!doctype html><style>html{background:#0000ff}</style><body>'),
    width: 131, height: 117, scale: 0.5,
  };
  try {
    const [, pixels] = await ask({type: 'webp', quality: 85}, edge);
    const {data, info} = await sharp(pixels).removeAlpha().raw().toBuffer({resolveWithObject: true});
    const blue = data[(24 * info.width + info.width - 1) * 3 + 2];
    checks.check(info.width === 66 && info.height === 59 && Math.abs(blue - 193) <= 5,
                 'opaque WebP preserves the color of a fractional edge', `blue=${blue}`);
  } finally {
    rmSync(edge.file, {force: true});
  }

  // Identical pictures may share compression work. A small edit away from
  // the rejection samples must still change the result. Compare to a worker
  // with no compression history, including when writing to a file.
  checks.section('fresh pixels in repeated captures');
  const delta = fixture('changed-pixels-' + process.pid + '.html', '');
  const saved = delta + '.out';
  const source = delta + '.png';
  const webpSource = delta + '.webp';
  const jpegSource = delta + '.jpeg';
  const uncached = new ServeWorker(exe, [], {
    ...process.env, SHOT_PNG_HISTORY: '0', SHOT_JPEG_HISTORY: '0', SHOT_WEBP_HISTORY: '0',
    SHOT_THUMBNAILS: '0', SHOT_STREAM_WEBP: '0', SHOT_STREAM_JPEG: '0',
  });
  try {
    const patch = (color: string) => writeFileSync(delta,
        '<!doctype html><style>body{margin:0}main{position:absolute;inset:7px;' +
        'background:linear-gradient(133deg,#15385ad3,#afe6)}</style><main></main>' +
        '<b style="position:absolute;left:31px;top:19px;width:13px;height:9px;background:' +
        color + '"></b>');
    const base = {file: delta, width: 543, height: 333};
    for (const options of [
      {type: 'png', omitBackground: true},
      {type: 'jpeg', quality: 82},
      {type: 'webp', quality: 79, omitBackground: true},
      {type: 'webp', quality: 100, omitBackground: true},
    ]) {
      const input = {...base, ...options};
      const format = options.type + (options.quality ? ' ' + options.quality : '');
      patch('#1604fc');
      const [, reference] = await uncached.ask(input);
      let matched = reference.length > 0;
      for (let i = 0; i < 3; i++) {
        const [, actual] = await proc.ask(input);
        matched = matched && actual.equals(reference);
      }
      const [fileHeader] = await ask({path: saved}, input);
      checks.check(matched && fileHeader.ok === true && readFileSync(saved).equals(reference),
                   format + ' repeated captures match fresh buffer and file output');
      patch('#fc0814');
      const [, changed] = await uncached.ask(input);
      const [, updated] = await proc.ask(input);
      checks.check(changed.length > 0 && !changed.equals(reference) && updated.equals(changed),
                   format + ' sees edits away from the rejection samples');
      const other = options.type === 'png' ? {...input, omitBackground: false} :
          {...input, quality: 63};
      const [, next] = await uncached.ask(other);
      const [, actual] = await proc.ask(other);
      checks.check(next.length > 0 && !next.equals(changed) && actual.equals(next),
                   format + ' respects a change of alpha mode or quality');
    }

    checks.section('downscaled images respect edits and file access');
    const raw = {width: 1024, height: 544, channels: 4 as const};
    const thumbnail = {file: delta, width: 128, height: 68, omitBackground: true, allowFileAccess: true};
    writeFileSync(delta, '<!doctype html><style>body{margin:0}img{width:128px;display:block}</style>' +
        '<img src="' + path.basename(source) + '">');
    const pixels = Buffer.alloc(raw.width * raw.height * 4).fill(Buffer.from([40, 160, 200, 136]));
    // Level zero keeps the source size unchanged when the central stripe changes.
    const png = () => sharp(pixels, {raw}).png({compressionLevel: 0}).toBuffer();
    const first = await png();
    writeFileSync(source, first);
    const [, expected] = await uncached.ask(thumbnail);
    const repeated = async (reference: Buffer) => {
      for (let i = 0; i < 3; ++i) {
        const [status, actual] = await proc.ask(thumbnail);
        if (!status.ok || !actual.equals(reference)) return false;
      }
      return reference.length > 0;
    };
    checks.check(await repeated(expected), 'a repeated thumbnail keeps its color and alpha');
    pixels.fill(Buffer.from([230, 60, 40, 245]), 240 * raw.width * 4, 304 * raw.width * 4);
    const second = await png();
    writeFileSync(source, second);
    const [, edited] = await uncached.ask(thumbnail);
    checks.check(first.length === second.length && !edited.equals(expected) && await repeated(edited),
                 'an equal-length replacement at the same path changes the thumbnail');
    const blocked = {...thumbnail, allowFileAccess: false};
    const [, noFile] = await uncached.ask(blocked);
    const [deniedStatus, deniedImage] = await proc.ask(blocked);
    checks.check(deniedStatus.ok === true && noFile.length > 0 && !noFile.equals(edited) && deniedImage.equals(noFile),
                 'denied file access cannot reuse a previously visible thumbnail');

    // The level-zero PNG crosses both the 16 MiB and 17 MiB boundaries.
    // The blue rows are entirely in the tail. Give the parking writer time
    // to finish, then compare the entire image to a single-block source.
    const wide = {width: 2048, height: 2304, channels: 4 as const};
    const bands = Buffer.alloc(wide.width * wide.height * 4).fill(Buffer.from([...RED, 255]));
    bands.fill(Buffer.from([...BLUE, 255]), 2208 * wide.width * 4);
    const reduced = {...thumbnail, height: 144};
    await sharp(bands, {raw: wide}).png({compressionLevel: 1}).toFile(source);
    const [, compact] = await uncached.ask(reduced);
    const split = await sharp(bands, {raw: wide}).png({compressionLevel: 0}).toFile(source);
    const [splitStatus, splitPng] = await proc.ask({...reduced, pageGotoParams: {waitUntil: 'networkidle'}});
    const readback = decodePng(splitPng);
    checks.check(split.size > (17 << 20) && splitStatus.ok === true &&
                 sameRgb(rgb(readback, 50, 1), RED) && sameRgb(rgb(readback, 50, 143), BLUE) &&
                 readback.data.equals(decodePng(compact).data),
                 'a multi-block image retains its final rows after parking');

    checks.section('WebP downscaling matches a full decode');
    // Odd dimensions exercise the original Skia sampling coordinates.
    // More than 2^21 pixels spans even the largest lossless history window.
    const large = {width: 2053, height: 1031, channels: 4 as const};
    const rgba = Buffer.alloc(large.width * large.height * 4);
    for (let y = 0; y < large.height; ++y) {
      for (let x = 0; x < large.width; ++x) {
        const p = (y * large.width + x) * 4;
        rgba[p] = x + y;
        rgba[p + 1] = x ^ (y >> 2);
        rgba[p + 2] = y * 3;
        rgba[p + 3] = x + (y >> 1);
      }
    }
    writeFileSync(delta, '<!doctype html><style>body{margin:0}img{display:block}</style>' +
        '<img width="241" src="' + path.basename(webpSource) + '">' +
        '<img width="129" src="' + path.basename(webpSource) + '">');
    const downsized = {...thumbnail, width: 261, height: 210};
    for (const lossless of [false, true]) {
      const data = await sharp(rgba, {raw: large}).webp({lossless, effort: 0, quality: 81}).toBuffer();
      writeFileSync(webpSource, data);
      const [referenceStatus, reference] = await uncached.ask(downsized);
      const [sampleStatus, sample] = await proc.ask(downsized);
      const alpha = reference.length ? pixel(decodePng(reference), 79, 17)[3] : 0;
      checks.check(referenceStatus.ok === true && sampleStatus.ok === true &&
          alpha > 0 && alpha < 255 && sample.equals(reference),
          (lossless ? 'lossless' : 'lossy') + ' WebP preserves the downscaled alpha and RGB channels');
    }

    checks.section('JPEG downscaling matches a full decode through the odd final row');
    writeFileSync(delta, '<!doctype html><style>body{margin:0}img{display:block}</style>' +
        '<img width="241" src="' + path.basename(jpegSource) + '">');
    for (const progressive of [false, true]) {
      await sharp(rgba, {raw: large}).removeAlpha().jpeg({progressive, quality: 89}).toFile(jpegSource);
      const [, reference] = await uncached.ask(downsized);
      const [, actual] = await proc.ask(downsized);
      const image = decodePng(actual);
      checks.check(!sameRgb(rgb(image, 8, 10), rgb(image, 47, 118)) &&
                   image.data.equals(decodePng(reference).data),
                   (progressive ? 'progressive' : 'sequential') + ' JPEG keeps the original sampling');
    }
  } finally {
    await uncached.close();
    rmSync(jpegSource, {force: true});
    rmSync(webpSource, {force: true});
    rmSync(source, {force: true});
    rmSync(delta, {force: true});
    rmSync(saved, {force: true});
  }

  // Eleven 128-row bands exercise restart-number wraparound and the last
  // one-row interval. The short image is split after a single raster pass.
  checks.section('independent JPEG intervals and in-place lossless WebP');
  const intervals = fixture(`intervals-${process.pid}.html`,
      '<!doctype html><style>body{margin:0}main{height:100vh;background:' +
      'linear-gradient(117deg,#124becf0,#1a4e,#fa043476),repeating-linear-gradient(23deg,#ff03 0 4px,#10203099 8px 21px)}' +
      '</style><main></main>');
  const serial = new ServeWorker(exe, [], {...process.env, SHOT_JPEG_BLOCKS: '0'});
  try {
    for (const [width, height] of [[771, 1281], [703, 221]]) {
      const input = {file: intervals, width, height, type: 'jpeg', quality: 91};
      const [, reference] = await serial.ask(input);
      const [, actual] = await proc.ask(input);
      const [a, b] = await Promise.all([reference, actual].map(bytes => sharp(bytes).raw().toBuffer()));
      checks.check(a.length === width * height * 3 && a.equals(b),
                   `the JPEG at ${width}x${height} matches one sequential scan`);
    }
    for (const omitBackground of [false, true]) {
      const input = {file: intervals, width: 1031, height: 1033, omitBackground};
      const [, png] = await proc.ask(input);
      const [, compressed] = await ask({type: 'webp', quality: 100}, input);
      const [, again] = await proc.ask(input);
      const [a, b] = await Promise.all([png, compressed].map(bytes => sharp(bytes).ensureAlpha().raw().toBuffer()));
      checks.check(a.length === input.width * input.height * 4 && a.equals(b) && again.equals(png),
                   `lossless WebP preserves every channel and the next render (omitBackground=${omitBackground})`);
    }
  } finally {
    await serial.close();
    rmSync(intervals, {force: true});
  }

  // Go beyond the reusable bitmap and several 64 KiB writes. Noise ensures
  // that the codec reads literal spans even toward the end of the capture.
  const tile = 'webp-tile-' + process.pid + '.png';
  const tilePath = resolve('shot/testdata/out', tile);
  const fullSize = fixture('webp-pages-' + process.pid + '.html',
      '<!doctype html><style>body{margin:0;background:url(' + tile + ')}</style>');
  try {
    const raw = {width: 523, height: 317, channels: 3} as const;
    const source = noisyPixels(raw.width, raw.height);
    await sharp(source, {raw}).png().toFile(tilePath);
    const input = {file: fullSize, width: 2049, height: 2061, allowFileAccess: true};
    const [, reference] = await proc.ask(input);
    const [, compressed] = await ask({type: 'webp', quality: 100}, input);
    const [a, b] = await Promise.all([reference, compressed].map(bytes => sharp(bytes).ensureAlpha().raw().toBuffer()));
    checks.check(compressed.length > 128 * 1024 && compressed.readUInt32LE(4) + 8 === compressed.length &&
                 20 + compressed.readUInt32LE(16) + (compressed[16] & 1) === compressed.length,
                 'streamed WebP has exact RIFF and padded VP8L sizes',
                 [compressed.length, compressed.readUInt32LE(4), compressed.readUInt32LE(16)].join(' / '));
    const last = 3 * (((input.height - 1) % raw.height) * raw.width + (input.width - 1) % raw.width);
    checks.check(a.length === input.width * input.height * 4 && a.equals(b) &&
                 a.subarray(0, 3).equals(source.subarray(0, 3)) &&
                 a.subarray(-4, -1).equals(source.subarray(last, last + 3)),
                 'lossless WebP preserves every row past the reusable bitmap limit');

    // One image crosses between photographic variation, an eight-row
    // pattern, identical rows, and a single off-grid pixel. Use the original
    // RGB values as the oracle, including on the final partial strip.
    const mixed = {width: 1025, height: 519, channels: 3} as const;
    const pixels = noisyPixels(mixed.width, mixed.height);
    const stride = mixed.width * 3;
    for (let i = 0; i < stride * 128; ++i) {
      pixels[i] = ((i % stride) + (pixels[i] & 7)) & 255;
    }
    for (let y = 136; y < mixed.height; ++y) {
      const row = y < 256 ? 128 + y % 8 : 135;
      pixels.copy(pixels, y * stride, row * stride, (row + 1) * stride);
    }
    pixels[465 * stride + 317] ^= 1;
    await sharp(pixels, {raw: mixed}).png().toFile(tilePath);
    const [, mixedPng] = await ask(
        {type: 'png', width: mixed.width, height: mixed.height}, input);
    const actual = await sharp(mixedPng).removeAlpha().raw().toBuffer();
    checks.check(actual.equals(pixels),
                 'PNG preserves detailed, repeating and nearly repeating RGB strips');

    // With these multiples of 15 and 17, component * alpha / 255 is
    // integral. Both exports must return the original RGBA values.
    const rgba = {width: 811, height: 529, channels: 4} as const;
    const rgbaPixels = Buffer.alloc(rgba.width * rgba.height * 4);
    const rgbaNoise = noisyPixels(rgba.width, 128);
    for (let i = 0; i < rgba.width * 128; ++i) {
      const alpha = (i % 16) * 17;
      if (alpha === 0) continue;
      rgbaPixels[4 * i] = (rgbaNoise[3 * i] % 18) * 15;
      rgbaPixels[4 * i + 1] = (rgbaNoise[3 * i + 1] % 18) * 15;
      rgbaPixels[4 * i + 2] = (rgbaNoise[3 * i + 2] % 18) * 15;
      rgbaPixels[4 * i + 3] = alpha;
    }
    // Follow uncorrelated rows with seven-row cycles, identical rows and
    // a single changed alpha value just before the final partial strip.
    const rowBytes = rgba.width * 4;
    for (let y = 128; y < rgba.height; ++y) {
      const start = (y < 256 ? y % 7 : 1) * rowBytes;
      rgbaPixels.copy(rgbaPixels, y * rowBytes, start, start + rowBytes);
    }
    rgbaPixels[511 * rowBytes + 3] = 238;
    await sharp(rgbaPixels, {raw: rgba}).png().toFile(tilePath);
    for (const type of ['png', 'webp'] as const) {
      const [, encoded] = await ask({
        type, width: rgba.width, height: rgba.height, omitBackground: true,
        ...(type === 'webp' && {quality: 100}),
      }, input);
      checks.check((await sharp(encoded).ensureAlpha().raw().toBuffer()).equals(rgbaPixels),
                   `${type} preserves exact RGBA values at every multiple of 17 alpha`);
    }

    // High-entropy indexed images exercise the bounded matcher. Small
    // palettes also pack multiple indices per transformed pixel.
    const indexed = {width: 799, height: 401, channels: 3} as const;
    const indices = noisyPixels(indexed.width, indexed.height);
    for (const colors of [4, 13, 113, 256]) {
      const rgb = Buffer.alloc(indices.length);
      for (let i = 0; i < rgb.length; i += 3) {
        rgb.writeUIntBE(((indices[i] % colors) * 0x87e349) & 0xffffff, i, 3);
      }
      await sharp(rgb, {raw: indexed}).png().toFile(tilePath);
      const [, result] = await ask(
          {type: 'webp', quality: 100, width: indexed.width, height: indexed.height}, input);
      const decoded = await sharp(result).removeAlpha().raw().toBuffer();
      checks.check(decoded.equals(rgb), 'lossless WebP preserves a ' + colors + '-color palette');
    }
  } finally {
    rmSync(fullSize, {force: true});
    rmSync(tilePath, {force: true});
  }

  checks.section('changing pixels and odd strip boundaries');
  // Four complete 128-row strips and a final single row. The first and last
  // stay identical when the middle changes, including at the same file URL.
  const stripFile = (color: string, extra = '') => fixture(`strip-${process.pid}.html`,
      '<!doctype html><body style="margin:0"><div style="height:128px;background:#f00"></div>' +
      `<div style="height:255px;background:${color};opacity:.5"></div>` +
      '<div style="margin-top:17px;height:113px;background:#0f0"></div>' + extra);
  const strips = {file: stripFile('#f00'), width: 1025, height: 513, omitBackground: true};
  try {
    const [, first] = await proc.ask(strips);
    stripFile('#00f');
    const [, changed] = await proc.ask(strips);
    const [, repeated] = await proc.ask(strips);
    const [, reused] = await proc.ask(strips);
    const a = decodePng(first), b = decodePng(changed);
    checks.check(sameRgb(rgb(a, 512, 256), RED) && sameRgb(rgb(b, 512, 256), [0, 0, 255]),
                 'changing a file updates the affected rows');
    checks.check(changed.equals(repeated) && repeated.equals(reused),
                 'unchanged strips have identical compressed bytes');
    checks.check(pixel(b, 0, 386)[3] === 0 && sameRgb(rgb(b, 1024, 512), GREEN),
                 'the transparent gap and the final odd pixel survive');

    // A tiny update away from a strip's top left and centre must invalidate
    // its compressed bytes even if both sampled pixels still match.
    stripFile('#00f', '<div style="position:absolute;left:73px;top:171px;width:1px;height:1px;background:#0f0"></div>');
    const [, patch] = await proc.ask(strips);
    checks.check(sameRgb(rgb(decodePng(patch), 73, 171), GREEN),
                 'a one-pixel change outside the quick check invalidates the strip');
    stripFile('#00f');
    const [, indexed] = await ask({type: 'webp', quality: 100}, strips);
    const palette = await sharp(indexed).ensureAlpha().raw().toBuffer();
    checks.check(palette.equals(Buffer.from(b.data)), 'in-place WebP palette packing preserves transparency');
    const [, lossy] = await ask({type: 'webp', quality: 85}, strips);
    const {data, info} = await sharp(lossy).ensureAlpha().raw().toBuffer({resolveWithObject: true});
    let alpha = info.width === 1025 && info.height === 513;
    for (let i = 3; alpha && i < data.length; i += 4) alpha = data[i] === b.data[i];
    checks.check(alpha, 'lossy WebP keeps every alpha sample across row pairs');
    const middle = (256 * info.width + 512) * 4;
    checks.check(data[middle + 2] > 240 && data[middle] < 15 && data[data.length - 3] > 240,
                 'WebP preserves blue in the middle and green on the last row');
    stripFile('#f00');
    const [, restored] = await proc.ask(strips);
    checks.check(restored.equals(first), 'restoring the input after switching formats restores the PNG');
  } finally {
    rmSync(strips.file, {force: true});
  }

  // A backdrop blur can sample the padding below a short final strip.
  // A taller page in the same worker must not leave its pixels there.
  const glass = {
    file: fixture(`glass-${process.pid}.html`,
        '<!doctype html><style>html,body{margin:0;height:100%;background:linear-gradient(118deg,#0000,#26f563)}' +
        'section{position:absolute;bottom:-24px;left:9%;width:95%;height:60%;border-radius:33px;' +
        'backdrop-filter:blur(11px);background:#fff2}</style><section></section>'),
    width: 722, height: 678, scale: 1.25, omitBackground: true,
  };
  const glassStrips = new ServeWorker(exe, [], {
    ...process.env, SHOT_STRIP_RASTER_PIXELS: '0', SHOT_SINGLE_STRIP: '0', SHOT_RASTER_THREADS: '1',
  });
  try {
    const [, before] = await glassStrips.ask(glass);
    const [, taller] = await glassStrips.ask({...glass, height: 763});
    const [, after] = await glassStrips.ask(glass);
    checks.check(before.length > 0 && taller.length > 0 && !before.equals(taller) && before.equals(after),
                 'backdrop blur at the bottom edge is independent of the preceding image');

    // Each filter reads the shadow behind it. The bottom cards also sample
    // the very last row, where a clip alone leaves the device too tall.
    writeFileSync(glass.file, '<!doctype html><style>body{margin:0;background:linear-gradient(45deg,#38a,#952);' +
        'display:grid;grid-template-columns:repeat(8,1fr);gap:12px;height:100vh}' +
        'div{padding:4px;backdrop-filter:blur(12px) hue-rotate(60deg) saturate(.5);' +
        'border-radius:17px;box-shadow:0 8px 12px #0004;border:1px solid #fff7}</style>' + '<div></div>'.repeat(24));
    const cards = {file: glass.file, width: 1800, height: 1080};
    const [, single] = await proc.ask(cards);
    const [, bands] = await glassStrips.ask(cards);
    const expected = decodePng(single);
    checks.check(!sameRgb(rgb(expected, 50, 50), rgb(expected, 1700, 1000)) &&
                 expected.data.equals(decodePng(bands).data),
                 'backdrop, shadow and actual device edge agree on one canvas and in strips');

    // The blur radius is in the element's space. Rotating the layer can
    // also change the sampling grid if the snapshot ends at a strip edge.
    const transformed = {file: glass.file, width: 500, height: 1140};
    for (const transform of ['scaleY(2)', 'rotate(17deg)', 'scaleY(2) skewY(10deg)']) {
      writeFileSync(glass.file, '<!doctype html><style>body{margin:0;background:#201634}' +
          'main{height:100vh;display:grid;gap:8px}' +
          'div{background:#fff1;border:2px solid #fff9;transform:' + transform + ';' +
          'backdrop-filter:blur(13px) contrast(1.5)}</style>' +
          '<section style="position:absolute;top:310px;left:18px;width:77%;height:320px;background:#0fa"></section>' +
          '<main>' + '<div></div>'.repeat(4) + '</main>');
      const [wholeHeader, whole] = await proc.ask(transformed);
      const [stripHeader, strips] = await glassStrips.ask(transformed);
      const reference = decodePng(whole);
      checks.check(wholeHeader.ok === true && stripHeader.ok === true &&
                   !sameRgb(rgb(reference, 2, 2), rgb(reference, 215, 434)) &&
                   reference.data.equals(decodePng(strips).data),
                   `overlapping backdrops with ${transform} agree with the full canvas`);
    }

    // The two branches can share a blur within this graph. A new request
    // must always use the current pixels even at the same URL and dimensions.
    const branches = async (shared: boolean, color: string) => {
      writeFileSync(glass.file, '<!doctype html><style>body{margin:0}div{width:100vw;height:100vh;' +
          'background:linear-gradient(35deg,#127 32%,' + color + ' 32%);filter:url(#fx)}</style>' +
          '<svg width="0" height="0" style="position:absolute"><defs><filter id="fx">' +
          '<feGaussianBlur in="SourceGraphic" stdDeviation="7" result="a"/>' +
          '<feColorMatrix in="a" type="hueRotate" values="87" result="red"/>' +
          (shared ? '' : '<feGaussianBlur in="SourceGraphic" stdDeviation="7" result="b"/>') +
          '<feColorMatrix in="' + (shared ? 'a' : 'b') + '" type="saturate" values="1.3" result="blue"/>' +
          '<feBlend in="red" in2="blue" mode="screen"/></filter></defs></svg><div></div>');
      const [, png] = await proc.ask({file: glass.file, width: 512, height: 326});
      return decodePng(png).data;
    };
    const shared = await branches(true, '#ea3');
    const changed = await branches(true, '#238');
    checks.check(!shared.equals(changed) && shared.equals(await branches(false, '#ea3')) &&
                 changed.equals(await branches(false, '#238')),
                 'shared SVG inputs agree with independent branches after a source change');
  } finally {
    await glassStrips.close();
    rmSync(glass.file, {force: true});
  }

  checks.section('streaming PNG downscaling');
  const photoName = `downsample-${process.pid}.png`;
  const photo = resolve('shot/testdata/out', photoName);
  const downsample = {
    file: fixture(`downsample-${process.pid}.html`,
        `<!doctype html><style>body{margin:0}</style><img width="513" height="261" src="${photoName}">`),
    width: 513, height: 261, allowFileAccess: true, omitBackground: true,
  };
  try {
    // Every pair of source rows has a different color. An incomplete
    // batch, a skipped input row or an incorrect last pair is visible.
    const pairBytes = 1026 * 2 * 4;
    const data = Buffer.alloc(pairBytes * 261);
    for (let y = 0; y < 261; ++y) {
      data.fill(Buffer.from([y % 256, 255 - y % 256, 47, 255]), y * pairBytes, (y + 1) * pairBytes);
    }
    const source = () => sharp(data, {raw: {width: 1026, height: 522, channels: 4}}).png().toBuffer();
    writeFileSync(photo, await source());
    const [, original] = await proc.ask(downsample);
    const image = decodePng(original);
    let intact = true;
    for (let y = 0; intact && y < 261; ++y) {
      intact = sameRgb(rgb(image, 511, y), [y % 256, 255 - y % 256, 47]);
    }
    checks.check(intact, 'all pairs of source rows survive a non-aligned batch length');
    data.fill(0, data.length - pairBytes);
    writeFileSync(photo, await source());
    const [, changed] = await proc.ask(downsample);
    const next = decodePng(changed);
    checks.check(pixel(next, 512, 260)[3] === 0 && sameRgb(rgb(next, 512, 259), [3, 252, 47]),
                 'overwriting the source changes the last row and preserves its neighbour');

    // Same non-uniform pixels, once as PNG and once as an APNG with a
    // single independent frame. A different resize path changes rounding.
    const width = 1027;
    const height = 523;
    const odd = Buffer.alloc(width * height * 4);
    for (let i = 0; i < odd.length; i += 4) {
      odd.writeUInt32LE(Math.imul(i + 1, 0x9e3779b1) >>> 0, i);
    }
    const still = await sharp(odd, {raw: {width, height, channels: 4}}).png().toBuffer();
    writeFileSync(photo, still);
    const [, plain] = await proc.ask(downsample);
    const chunk = (name: 'acTL' | 'fcTL', fields: number[]): Buffer => {
      const bytes = Buffer.alloc(12 + (name === 'acTL' ? 8 : 26));
      bytes.writeUInt32BE(bytes.length - 12);
      bytes.write(name, 4, 'ascii');
      fields.forEach((value, i) => bytes.writeUInt32BE(value, 8 + 4 * i));
      bytes.writeUInt32BE(crc32(bytes.subarray(4, -4)), bytes.length - 4);
      return bytes;
    };
    // Insert animation control and frame control just after IHDR.
    writeFileSync(photo, Buffer.concat([
      still.subarray(0, 33), chunk('acTL', [1]), chunk('fcTL', [0, width, height]),
      still.subarray(33),
    ]));
    const [, single] = await proc.ask(downsample);
    checks.check(plain.length > 0 && plain.equals(single),
                 'one independent APNG frame is downscaled exactly like the same PNG');

    // Sequential and progressive scans carry the same coefficients, even
    // at the partial MCU on the last row and the right edge.
    const raw = {width: 1027, height: 523, channels: 3} as const;
    const sample = noisyPixels(raw.width, raw.height);
    const jpegPair = await Promise.all([false, true].map(progressive =>
      sharp(sample, {raw}).jpeg({quality: 87, progressive, chromaSubsampling: '4:2:0'}).toBuffer()));
    for (const [w, h] of [[raw.width, raw.height], [257, 131]]) {
      const input = {...downsample, width: w, height: h};
      writeFileSync(input.file, '<!doctype html><style>body{margin:0}</style>' +
          '<img width="' + w + '" height="' + h + '" src="' + photoName + '">');
      writeFileSync(photo, jpegPair[0]);
      const [, sequential] = await proc.ask(input);
      writeFileSync(photo, jpegPair[1]);
      const [, progressive] = await proc.ask(input);
      const expected = decodePng(sequential);
      checks.check(!sameRgb(rgb(expected, 1, 1), rgb(expected, 13, 28)) &&
                   expected.data.equals(decodePng(progressive).data),
                   'progressive and sequential JPEG decode identically at ' + w + 'x' + h);
    }

    // Keep the image's full resolution through decode on one axis. The
    // stronger reduction on the other axis requests mip levels from Skia.
    // For each 2x2 or 2x3 kernel the extra 1, 2 and 3 all round down to
    // zero when the original weights are applied before the final shift.
    const scaled = {...downsample, width: 136, height: 348};
    writeFileSync(scaled.file, '<!doctype html><style>body{margin:0}</style>' +
        `<img width="136" height="348" src="${photoName}">`);
    const bands = new ServeWorker(exe, [], {...process.env, SHOT_STRIP_RASTER_PIXELS: '0'});
    try {
      const color = Buffer.from([23, 102, 244, 255]);
      const expected = Buffer.alloc(scaled.width * scaled.height * 4, color);
      const pair = Buffer.from([24, 104, 247, 255, ...color]);
      for (const height of [522, 523]) {
        const stride = 1026 * 4;
        const pixels = Buffer.alloc(stride * height, color);
        for (let y = 0; y < height; y += 2) pixels.fill(pair, y * stride, (y + 1) * stride);
        writeFileSync(photo, await sharp(pixels, {raw: {width: 1026, height, channels: 4}}).png().toBuffer());
        const [, full] = await proc.ask(scaled);
        const [, strips] = await bands.ask(scaled);
        checks.check(expected.equals(decodePng(full).data) && expected.equals(decodePng(strips).data),
                     `mipmap rounding matches with one surface or several strips (height=${height})`);
      }

      // One source, two different reductions. Its first reader may build
      // fewer levels than the second one needs. Compare each crop with
      // the same scale drawn alone, in both orders and across workers.
      const setSource = async (width: number, height: number) => {
        const raw = {width, height, channels: 3} as const;
        await sharp(noisyPixels(width, height), {raw}).png().toFile(photo);
      };
      const draw = async (worker: ServeWorker, widths: number[], hide = -1) => {
        const width = widths.reduce((sum, w) => sum + w);
        writeFileSync(scaled.file, '<!doctype html><style>body{display:flex;margin:0}</style>' +
            widths.map((w, i) => i === hide ? '<div style="width:' + w + 'px"></div>' :
                '<img width="' + w + '" height="348" src="' + photoName + '">').join(''));
        const [, image] = await worker.ask({...scaled, width});
        return decodePng(image);
      };
      // Compare at identical device coordinates in each raster mode.
      // Fractional sampling can round differently at another strip origin.
      await setSource(1026, 523);
      for (const widths of [[454, 119], [119, 454]]) {
        const split = widths[0] * 4;
        for (const worker of [proc, bands]) {
          const left = await draw(worker, widths, 1);
          const right = await draw(worker, widths, 0);
          const both = await draw(worker, widths);
          let same = both.width === left.width && both.width === right.width &&
              both.height === 348 && left.height === 348 && right.height === 348 &&
              pixel(left, 1, 1)[3] === 255 && pixel(right, widths[0] + 1, 1)[3] === 255;
          for (let y = 0; same && y < both.height; y++) {
            const r = row(both, y);
            same = r.subarray(0, split).equals(row(left, y).subarray(0, split)) &&
                r.subarray(split).equals(row(right, y).subarray(split));
          }
          checks.check(same, 'shared mip levels match separate draws (first width=' + widths[0] +
                       ', strips=' + (worker === bands) + ')');
        }
      }
      // Also compare raster modes directly at an aligned 3:2 reduction.
      await setSource(1024, 522);
      for (const widths of [[454, 119], [119, 454]]) {
        const full = await draw(proc, widths);
        const strips = await draw(bands, widths);
        checks.check(full.data.equals(strips.data),
                     'shared mip levels agree across strip boundaries (first width=' + widths[0] + ')');
      }
    } finally {
      await bands.close();
    }
  } finally {
    rmSync(downsample.file, {force: true});
    rmSync(photo, {force: true});
  }

  checks.section('long HTML values and repeated inline styles');
  const text = 'ab'.repeat(4096);
  const longHtml = (key: string, prefix: string) => fixture(`literal-${process.pid}.html`,
      `<!doctype html><meta charset=utf-8><!--${prefix}${text}-->\r\n` +
      `<style>/*${text}*/body{margin:0}div{height:40px;background:red}` +
      'div[data-key$="blue"][title$="&end"]{background:#06c}' +
      'div[data-key$="lime"]:not([data-key^="ab"])[title$="&end"]{background:lime}</style>' +
      `<style>/*${text}*/@media (min-width:120px){div{background:red!important}}</style>` +
      `<div data-key="${prefix}${text}${key}" title='${text}&amp;end'></div>`);
  const literal = {file: longHtml('blue', ''), width: 96, height: 40};
  try {
    const [, blue] = await proc.ask(literal);
    longHtml('lime', '字符');
    const [, green] = await proc.ask(literal);
    checks.check(sameRgb(rgb(decodePng(blue), 10, 10), BLUE) &&
                     sameRgb(rgb(decodePng(green), 10, 10), GREEN),
                 'quoted attributes retain their suffix, entities and Unicode after a same-URL edit');
    const [, wide] = await proc.ask({...literal, width: 140});
    const [, narrow] = await proc.ask(literal);
    checks.check(sameRgb(rgb(decodePng(wide), 10, 10), [255, 0, 0]) && narrow.equals(green),
                 'multiple inline sheets re-evaluate media queries at each viewport width');
  } finally {
    rmSync(literal.file, {force: true});
  }

  checks.section('bad input is answered, not fatal');
  [header, payload] = await proc.ask({file: corpus, tile: {height: 32001}});
  checks.check(header.ok === false && payload.length === 0, 'a tile taller than the paint limit is rejected');
  checks.check(err(header).includes('tile.height') && err(header).includes('32000'), 'and the error names the supported tile.height range', err(header));

  [header] = await proc.ask({file: corpus, width: '1248'});
  checks.check(header.ok === false, 'a string where a number belongs is rejected');
  checks.check(err(header).includes('width'), 'the error names the field', err(header));

  [header] = await proc.ask({file: features, fullPage: true, clip: {x: 0, y: 0, width: 10, height: 10}});
  checks.check(header.ok === false, 'fullPage and clip together are rejected');
  checks.check(err(header).includes('fullPage'), 'and the error says why', err(header));

  [header] = await proc.ask({file: features, type: 'jpeg', omitBackground: true});
  checks.check(header.ok === false, 'omitBackground on a jpeg is rejected, not silently dropped');
  checks.check(err(header).includes('alpha'), 'and the error says why', err(header));

  [header] = await proc.ask({file: features, pngCompression: 'balanced'});
  checks.check(header.ok === false, 'the removed PNG compression mode is rejected');
  checks.check(err(header).includes('removed'), 'and the error explains that it is gone', err(header));

  [header] = await proc.ask({file: features, selector: '!!not a selector'});
  checks.check(header.ok === false, 'an invalid selector is rejected');
  checks.check(err(header).includes('selector'), 'and named', err(header));

  checks.section('the stream survived all of that');
  [header, payload] = await proc.ask(request);
  checks.check(header.ok === true, 'a good request after five bad ones still works');
  checks.check(sha256(payload) === digests[0], 'and produces the same bytes as the first');

  checks.section('closing stdin exits cleanly');
  const code = await proc.close(60_000);
  checks.check(code === 0, 'exit code is 0', String(code));

  return checks.finish();
}

const cli = cac('pnpm verify:serve');
cli.command('<exe>', 'exercise shotium --serve over its own protocol')
    .option('--corpus <file>', 'the document both entry points render', {default: 'shot/testdata/render_corpus.html'})
    .option('--features <file>', 'the page whose geometry is asserted', {default: 'shot/testdata/features.html'})
    .option('--width <px>', 'corpus viewport width', {default: 1248})
    .option('--height <px>', 'corpus viewport height', {default: 1320})
    .action(async (exe: string, options: {corpus: string; features: string; width: number; height: number}) => {
      process.exitCode = await main(exe, {...options, width: Number(options.width), height: Number(options.height)});
    });
cli.help();
cli.parse();
