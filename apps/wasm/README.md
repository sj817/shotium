# shotium as WebAssembly

[中文](README.zh.md)

The shotium engine compiled to WebAssembly: Blink lays a document out and Skia draws it, inside a browser Worker, Node, or any other host that has WebAssembly and cannot load a native binary. It is the same engine as the native packages. Given the same font files it renders the same pixels as the Windows engine: every page of the engine's reftests and two 40,000-pixel articles compare identical.

The module has one thread and needs no `SharedArrayBuffer`, so a page does not have to be cross-origin isolated to use it. It needs WebAssembly SIMD: Chrome and Edge 91, Firefox 89, Safari 16.4, Node 16.4 or later.

This directory is not published yet. Build the module, then import `index.mjs`.

```sh
pnpm build:wasm        # writes apps/wasm/dist/shotium.mjs and shotium.wasm
pnpm verify:wasm       # checks it under Node, against out/Shot's engine
```

## Use

```js
import {createShotium} from './apps/wasm/index.mjs';

const shotium = await createShotium();
shotium.addFont(await (await fetch('/fonts/Inter.ttf')).arrayBuffer());

const {image} = await shotium.render('<h1>Hello</h1>', {viewport: {width: 600, height: 200}});
```

`createShotium()` starts the engine, which takes about 50 ms once the module is compiled. Blink starts once per instance, so keep the result and reuse it: a first capture pays for cold caches, and the ones after it are several times faster.

### What an instance does not have

| | A native engine | This module |
|---|---|---|
| Fonts | The system's | Only the ones given to `addFont()` |
| Subresources | Fetched over the network | Supplied with `addResource()`, or fetched by `render()` |
| Threads | A pool for raster and encoding | One |
| HEIC/HEIF images | Through the system's libheif | Not decoded: libheif is LGPL, and Chrome does not show HEIC either |

**Fonts.** A family is found by any name its fonts carry, localized ones included (`微软雅黑` as well as `Microsoft YaHei`), and a variable font by each of its named instances, as a desktop lists them. The generic families mean what they do in Chrome: `serif` is Times New Roman, `sans-serif` Arial, `monospace` Courier New; when those are not there, the first font added stands in. `system-ui` is the family `systemFont` names, or nothing. A character no font of the document's has is looked for the way Windows and Linux look: in the families Windows prefers for its script, then in every font added, in order. An instance needs at least one font: a capture before the first `addFont()` is refused.

**Subresources.** A synchronous call into WebAssembly cannot wait for its host, so a capture is given what it needs beforehand. `screenshot()` renders with what has been supplied and returns the URLs that were asked for and not found. `render()` does that for you: it lays the document out without drawing it, fetches what it asked for with `fetch`, supplies it, and repeats until nothing new is asked for; then it captures once. What it could not fetch is left in `missing`.

`data:` URLs need none of this; they are decoded in place.

**Encoding.** A document passed as a string is UTF-8 whatever its markup declares. Passed as bytes, it is decoded the way a file would be: by its byte order mark, its `<meta charset>`, or detection.

## API

```ts
createShotium(options?: {wasm?: Bytes | string | URL, fonts?: Bytes[], systemFont?: string}): Promise<Shotium>
```

- `wasm`: the compiled module's bytes or a URL for them. By default `shotium.wasm` is loaded from beside the loader.
- `fonts`: fonts to add before the first capture.
- `systemFont`: the family CSS `system-ui` means, the interface font a native engine reads from its desktop: `'Segoe UI'` on an English Windows, `'Microsoft YaHei UI'` on a Chinese one.

```ts
shotium.addFont(bytes): number
shotium.addResource(url, bytes, contentType?): void
shotium.clearResources(): void
shotium.screenshot(html, options?): {image: Uint8Array, missing: string[], stats: CaptureStats}
shotium.render(html, options?): Promise<{image: Uint8Array, missing: string[], stats: CaptureStats}>
shotium.screenshotTiles(html, options): {tiles: Tile[], missing: string[], stats: CaptureStats}
shotium.renderTiles(html, options): Promise<{tiles: Tile[], missing: string[], stats: CaptureStats}>
```

`stats` is the Node package's: requests, bytes, and milliseconds per phase. The tiles methods are the Node package's `screenshotTiles()`: `options.tile.height` slices the region, at most 32,000 CSS pixels a tile, each encoded on its own and placed by `x`, `y`, `width` and `height` in CSS pixels of the document, all from one load and layout.

The module can grow to 4 GB. If it traps -- it runs out of memory, or reaches one of the few paths it has no code for -- the call throws and so does every later call on that instance; create another.

`options` are the Node package's [`ScreenshotOptions`](../typescript/README.md) with the same names and defaults: `type`, `quality`, `scale`, `fullPage`, `selector`, `clip`, `omitBackground`, `viewport`, `pageGotoParams`. `file` is the document's URL here, the one relative references resolve against, and nothing is fetched for it; it defaults to `http://localhost/`. The options that name a file system or a network (`path`, `cache`, `headers`, `allowFileAccess`) are rejected. `render()` also takes `fetch`, used instead of the global one.

## Demo

```sh
node apps/wasm/demo/serve.mjs      # http://localhost:8787/demo/
```

The page runs the engine in a Worker. Add fonts from files, or from the computer in a browser that has the Local Font Access API, then render.

## Size

The module is 25.6 MiB, 10.2 MiB with gzip and 7.8 MiB with Brotli.

## Speed

On one thread, measured in Node 24 on a desktop x64: the engine starts in about 120 ms; a warm 800x600 card takes 16 ms; the Bilibili articles in `shot/testdata` (1440 wide, 41,490 and 46,384 pixels tall, 50-64 photographs) take 0.74 s and 2.75 s warm, 1.2 s and 3.1 s on first sight, fetching included. Most of a long page's time is resampling its photographs, compressing the PNG and decoding JPEGs; a native engine spreads those over threads.

How the port works, and what it changes in the engine, is in [apps/docs/wasm.md](../docs/wasm.md).
