// Checks the WebAssembly package in real browsers: a page there starts a
// pool, which is a module Worker, and renders documents this Node renders
// too. The encoded images must be the same bytes.
//
//   pnpm verify:wasm-browser                       # every browser found
//   pnpm verify:wasm-browser --browser chrome      # one, and it must be there
//
// The browser needs no driver: it is opened headless on a page served from
// here, and the page posts its results back.

import assert from 'node:assert/strict';
import {existsSync, readFileSync} from 'node:fs';
import {mkdtemp, rm} from 'node:fs/promises';
import {createServer} from 'node:http';
import type {AddressInfo} from 'node:net';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

import {cac} from 'cac';
import {execa} from 'execa';
import pc from 'picocolors';

import {resolve} from '../lib/repo.ts';

const cli = cac('pnpm verify:wasm-browser')
    .option('--browser <name>', 'chrome, edge or firefox; it must be installed')
    .option('--timeout <seconds>', 'how long one browser may take', {default: 120});
cli.command('', 'check the WebAssembly package in browsers').action(() => {});
cli.help();
const {options} = cli.parse();
if (options.help) process.exit(0);

const programs = process.env.ProgramFiles ?? 'C:\\Program Files';
const programs86 = process.env['ProgramFiles(x86)'] ?? 'C:\\Program Files (x86)';
const candidates: Record<string, string[]> = {
  chrome: [path.join(programs, 'Google/Chrome/Application/chrome.exe'), '/usr/bin/google-chrome',
           '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'],
  edge: [path.join(programs86, 'Microsoft/Edge/Application/msedge.exe'), '/usr/bin/microsoft-edge',
         '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge'],
  firefox: [path.join(programs, 'Mozilla Firefox/firefox.exe'), '/usr/bin/firefox',
            '/Applications/Firefox.app/Contents/MacOS/firefox'],
};
if (options.browser && !candidates[options.browser]) {
  console.error(pc.red(`--browser takes ${Object.keys(candidates).join(', ')}`));
  process.exit(2);
}
const browsers = Object.entries(candidates)
    .filter(([name]) => !options.browser || name === options.browser)
    .flatMap(([name, files]) => files.filter(existsSync).slice(0, 1).map((file) => ({name, file})));
if (!browsers.length) {
  console.error(pc.red(`no ${options.browser ?? 'browser'} found`));
  process.exit(2);
}
if (!existsSync(resolve('apps/wasm/dist/shotium.wasm'))) {
  console.error(pc.red('no apps/wasm/dist/shotium.wasm; run pnpm build:wasm first'));
  process.exit(2);
}

const files: Record<string, string> = {
  '/roboto.woff2': resolve('apps/benchmark/fixtures/assets/Roboto-Regular.woff2'),
  '/ahem.ttf': resolve('shot/testdata/ahem.ttf'),
  '/checker.png': resolve('shot/testdata/checker.png'),
};
const css = `@font-face { font-family: Roboto; src: url(/roboto.woff2) format("woff2"); }
@font-face { font-family: Unused; src: url(/unused.woff2) format("woff2"); }`;

// Runs in the page and in this Node, so it uses nothing but its arguments.
const documents = [
  '<body style="margin:12px;font:24px Roboto">Named font <img src="/checker.png" width="40" height="40">',
  '<body style="margin:12px;font:italic bold 20px sans-serif">Fallback font',
  '<body style="margin:0;background:linear-gradient(90deg,#f6aa77,#7aa2f7)"><p style="font-size:40px">Gradient',
];

const page = `<!doctype html><meta charset="utf-8"><script type="module">
const report = (body) => fetch('/report', {method: 'POST', body: JSON.stringify(body)});
try {
  const {createPool, fontsFromCSS} = await import('/wasm/index.mjs');
  const pool = await createPool({size: 2, fonts: await fontsFromCSS('/fonts.css')});
  let ticks = 0;
  const timer = setInterval(() => ticks++, 1);
  const results = await Promise.all(${JSON.stringify(documents)}.map((html) =>
      pool.render(html, {file: location.href, viewport: {width: 400, height: 120}})));
  clearInterval(timer);
  await pool.close();
  await report({ticks, results: results.map(({image, missing, missingFonts}) =>
      ({image: Array.from(image), missing, missingFonts}))});
} catch (error) {
  await report({error: String(error?.stack ?? error)});
}
</script>`;

interface Report {
  error?: string;
  ticks: number;
  results: {image: number[]; missing: string[]; missingFonts: string[]}[];
}
let received: (report: Report) => void = () => {};
let requested: string[] = [];
const types: Record<string, string> = {
  '.mjs': 'text/javascript', '.wasm': 'application/wasm', '.png': 'image/png', '.woff2': 'font/woff2', '.ttf': 'font/ttf',
};
const server = createServer((request, response) => {
  const {pathname} = new URL(request.url ?? '/', 'http://localhost');
  requested.push(pathname);
  if (pathname === '/report') {
    const chunks: Buffer[] = [];
    request.on('data', (chunk) => chunks.push(chunk));
    request.on('end', () => {
      response.end();
      received(JSON.parse(Buffer.concat(chunks).toString()) as Report);
    });
    return;
  }
  if (pathname === '/') {
    response.setHeader('content-type', 'text/html');
    response.end(page);
  } else if (pathname === '/fonts.css') {
    response.setHeader('content-type', 'text/css');
    response.end(css);
  } else {
    const inPackage = /^\/wasm\/((?:dist\/)?[\w-]+\.(?:mjs|wasm))$/.exec(pathname);
    const file = inPackage ? resolve('apps/wasm', inPackage[1]) : files[pathname];
    if (!file || !existsSync(file)) {
      response.writeHead(404).end();
      return;
    }
    response.setHeader('content-type', types[path.extname(file)] ?? 'application/octet-stream');
    response.end(readFileSync(file));
  }
});
await new Promise<void>((done) => server.listen(0, '127.0.0.1', done));
const origin = `http://127.0.0.1:${(server.address() as AddressInfo).port}/`;

const {createShotium, fontsFromCSS} = await import(pathToFileURL(resolve('apps/wasm/index.mjs')).href);
const here = await createShotium({fonts: await fontsFromCSS(`${origin}fonts.css`)});
const expected: Uint8Array[] = [];
for (const html of documents) {
  const {image} = await here.render(html, {file: origin, viewport: {width: 400, height: 120}});
  expected.push(image);
}

let failed = 0;
for (const {name, file} of browsers) {
  const profile = await mkdtemp(path.join(os.tmpdir(), 'shot-verify-browser-'));
  requested = [];
  const reported = new Promise<Report>((done) => {
    received = done;
  });
  const flags = name === 'firefox' ?
      ['--headless', '--no-remote', '--profile', profile, origin] :
      ['--headless=new', '--no-first-run', '--disable-gpu', `--user-data-dir=${profile}`,
       ...(process.env.CI ? ['--no-sandbox'] : []), origin];
  const child = execa(file, flags, {reject: false, stdio: 'ignore'});
  let timer: NodeJS.Timeout | undefined;
  try {
    const report = await Promise.race([reported, new Promise<never>((_, reject) => {
      timer = setTimeout(() => reject(new Error(`no result in ${options.timeout} s`)), Number(options.timeout) * 1000);
    })]);
    if (report.error) throw new Error(report.error);
    for (const [index, result] of report.results.entries()) {
      assert.deepEqual([result.missing, result.missingFonts], [[], []], `document ${index + 1} lacked something`);
      assert.ok(Buffer.from(result.image).equals(Buffer.from(expected[index])),
          `document ${index + 1} is not the image Node renders`);
    }
    assert.ok(!requested.includes('/unused.woff2'), 'a font no document uses was fetched');
    assert.ok(report.ticks > 0, 'the page was blocked while rendering');
    console.log(`${pc.green('ok  ')} ${name}: ${report.results.length} documents, the same bytes as Node`);
  } catch (error) {
    failed++;
    console.log(`${pc.red('FAIL')} ${name}: ${error instanceof Error ? error.message : String(error)}`);
  } finally {
    clearTimeout(timer);
    child.kill();
    await child;
    await rm(profile, {recursive: true, force: true, maxRetries: 10, retryDelay: 300}).catch(() => {});
  }
}
server.closeAllConnections();
server.close();
process.exit(failed ? 1 : 0);
