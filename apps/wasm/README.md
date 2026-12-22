# shotium as WebAssembly

[中文](README.zh.md)

The shotium engine compiled to WebAssembly: Blink lays a document out and Skia draws it, inside a browser Worker, Node, or any other host that has WebAssembly and cannot load a native binary. It is the same engine as the native packages. Given the same font files it renders the same pixels as the Linux engine: every page of the engine's reftests and two 40,000-pixel articles compare identical. The Windows and macOS engines draw text with the system's own rasteriser, so glyph edges there differ.

The module has one thread and needs no `SharedArrayBuffer`, so a page does not have to be cross-origin isolated to use it. It needs WebAssembly SIMD: Chrome and Edge 91, Firefox 89, Safari 16.4, Node 16.4 or later.

```sh
npm install @pixel.js/shotium-wasm
```

One package for every platform. `@pixel.js/shotium-wasm/shotium.wasm` is the module itself, for a bundler or a host that wants it compiled ahead: pass it as `wasm`.

## Use

```js
import {createShotium} from '@pixel.js/shotium-wasm';

const shotium = await createShotium({fonts: [{family: 'Inter', src: '/fonts/Inter.woff2'}]});

const {image} = await shotium.render('<h1>Hello</h1>', {viewport: {width: 600, height: 200}});
```

`createShotium()` starts the engine, which takes about 50 ms once the module is compiled. Blink starts once per instance, so keep the result and reuse it: a first capture pays for cold caches, and the ones after it are several times faster.

### In a Worker, or several

A capture holds its thread until it is done. A pool runs engines in Workers, in a browser and in Node, so the page stays responsive and `size` documents render at once:

```js
const pool = await createPool({size: 2, fonts: await fontsFromCSS('/fonts.css')});
const {image} = await pool.render(html, {viewport: {width: 600, height: 200}});
await pool.close();
```

An engine that stops fails its own render and is replaced, and so is one whose memory passes `maxMemory`, 1 GiB by default: WebAssembly memory is only given back with its instance. Each engine holds its own copy of the fonts it uses.

In a browser, `fetch` reaches other origins only with their consent (CORS). Give `render()` a `fetch` that goes through your server for the ones that do not give it.

### What an instance does not have

| | A native engine | This module |
|---|---|---|
| Fonts | The system's | The ones you declare, loaded as documents use them |
| Subresources | Fetched over the network | Supplied with `addResource()`, or fetched by `render()` |
| Threads | A pool for raster and encoding | One |
| HEIC/HEIF images | Through the system's libheif | Not decoded: libheif is LGPL, and Chrome does not show HEIC either |

**Fonts.** Say what fonts there are, and `render()` loads the ones a document uses.

```js
import {createShotium, fontsFromCSS, localFonts, systemFonts} from '@pixel.js/shotium-wasm';

await createShotium({fonts: await systemFonts()});               // Node: what is installed
await createShotium({fonts: await localFonts()});                // Chromium, after a click: the same
await createShotium({fonts: await fontsFromCSS('/fonts.css')});  // any @font-face stylesheet
await createShotium({fonts: [
  {family: 'Inter', src: '/fonts/Inter.woff2', weight: '100 900'},
  {family: 'Noto Sans SC', src: '/fonts/sc-1.woff2', unicodeRange: 'U+4E00-9FFF'},
]});
```

- `systemFonts()` reads each file's names and character map, not its glyphs: 392 files took 0.3 s and 8 MB on one desktop, and a line in five scripts then loaded 7 of them. It takes `directories`, or `files` in an order of your own.
- A web font is loaded for the documents that name it and, within its `unicodeRange`, for characters nothing else has. A document's own `@font-face` of the same name wins. `fontsFromCSS()` reads Google Fonts' and Fontsource's stylesheets as they are.
- The image is the one an instance holding every declared font would make, whatever was rendered before.
- `addFont()` takes any of these later on, or a file's bytes: TrueType, OpenType, WOFF or WOFF2. Bytes are what the synchronous `screenshot()` needs, as it loads nothing.
- What could not be loaded is in `missingFonts`.

A family is found by any name its fonts carry, localized ones included (`微软雅黑` as well as `Microsoft YaHei`), and a variable font by each of its named instances, as a desktop lists them. The generic families mean what they do in Chrome: `serif` is Times New Roman, `sans-serif` Arial, `monospace` Courier New; when those are not there, the first font added stands in. `system-ui` is the family `systemFont` names, or nothing. A character no font of the document's has is looked for the way a Linux host looks: in the best font for the text's `lang`, then in every font added, those fontconfig prefers first. A missing Arial, Times New Roman or Courier New is replaced by its Liberation counterpart, as there. An instance needs at least one font, and a capture without any is refused.

**Subresources.** A synchronous call into WebAssembly cannot wait for its host, so a capture is given what it needs beforehand. `screenshot()` renders with what has been supplied and returns the URLs that were asked for and not found. `render()` does that for you: it lays the document out without drawing it, fetches what it asked for with `fetch`, supplies it, and repeats until nothing new is asked for; then it captures once. What it could not fetch is left in `missing`.

`data:` URLs need none of this; they are decoded in place.

**Encoding.** A document passed as a string is UTF-8 whatever its markup declares. Passed as bytes, it is decoded the way a file would be: by its byte order mark, its `<meta charset>`, or detection.

## API

```ts
createShotium(options?: {wasm?: Bytes | string | URL | WebAssembly.Module, fonts?: Font[], systemFont?: string}): Promise<Shotium>
createPool(options?: {...the same, size?: number, maxMemory?: number}): Promise<ShotiumPool>
```

- `wasm`: the compiled module's bytes or a URL for them. By default `shotium.wasm` is loaded from beside the loader.
- `fonts`: fonts to add before the first capture.
- `systemFont`: the family CSS `system-ui` means: `'Segoe UI'`, for example. Without it `system-ui` matches nothing, as in the Linux engine.

```ts
shotium.addFont(font | fonts): number
shotium.addResource(url, bytes, contentType?): void
shotium.clearResources(): void
shotium.screenshot(html, options?): {image: Uint8Array, missing: string[], missingFonts: string[], stats: CaptureStats}
shotium.render(html, options?): Promise<{image: Uint8Array, missing: string[], missingFonts: string[], stats: CaptureStats}>
shotium.screenshotTiles(html, options): {tiles: Tile[], missing: string[], missingFonts: string[], stats: CaptureStats}
shotium.renderTiles(html, options): Promise<{tiles: Tile[], missing: string[], missingFonts: string[], stats: CaptureStats}>
```

`stats` is the Node package's: requests, bytes, and milliseconds per phase. The tiles methods are the Node package's `screenshotTiles()`: `options.tile.height` slices the region, at most 32,000 CSS pixels a tile, each encoded on its own and placed by `x`, `y`, `width` and `height` in CSS pixels of the document, all from one load and layout.

The module can grow to 4 GB. If it traps -- it runs out of memory, or reaches one of the few paths it has no code for -- the call throws and so does every later call on that instance; create another.

`options` are the Node package's [`ScreenshotOptions`](../typescript/README.md) with the same names and defaults: `type`, `quality`, `scale`, `fullPage`, `selector`, `clip`, `omitBackground`, `viewport`, `pageGotoParams`. `file` is the document's URL here, the one relative references resolve against, and nothing is fetched for it; it defaults to `http://localhost/`. The options that name a file system or a network (`path`, `cache`, `headers`, `allowFileAccess`) are rejected. `render()` also takes `fetch`, used instead of the global one.

## Demo

```sh
node apps/wasm/demo/serve.mjs      # http://localhost:8787/demo/
```

The page runs the engine in a Worker. Choose font files, or use the computer's fonts in a browser that has the Local Font Access API, then render.

## Size

The module is 25.6 MiB, 10.2 MiB with gzip and 7.8 MiB with Brotli.

## Speed

On one thread, measured in Node 24 on a desktop x64: the engine starts in about 120 ms; a warm 800x600 card takes 16 ms; the Bilibili articles in `shot/testdata` (1440 wide, 41,490 and 46,384 pixels tall, 50-64 photographs) take 0.74 s and 2.75 s warm, 1.2 s and 3.1 s on first sight, fetching included. Most of a long page's time is resampling its photographs, compressing the PNG and decoding JPEGs; a native engine spreads those over threads.

How the port works, and what it changes in the engine, is in [apps/docs/wasm.md](../docs/wasm.md).

## Building it

From a checkout of the repository:

```sh
pnpm build:wasm            # writes apps/wasm/dist/shotium.mjs and shotium.wasm
pnpm verify:wasm           # checks it under Node; --fonts compares it with the Linux engine
pnpm verify:wasm-browser   # checks it in the browsers installed here
```
