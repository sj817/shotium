# shotium as WebAssembly

[中文](README.zh.md)

The shotium engine compiled to WebAssembly: Blink lays a document out and Skia draws it, inside a browser Worker, Node, or any other host that has WebAssembly and cannot load a native binary. It is the same engine as the native packages, and renders shapes, images and web fonts to the same pixels.

The module has one thread and needs no `SharedArrayBuffer`, so a page does not have to be cross-origin isolated to use it.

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

**Fonts.** The first font added is the default: it is what `sans-serif`, any other generic family, and any family nobody added resolve to. A character the document's fonts lack is looked for in every font added, in order. Add a Latin font first and a CJK font second and mixed text falls back the way it would on a desktop.

**Subresources.** A synchronous call into WebAssembly cannot wait for its host, so a capture is given what it needs beforehand. `screenshot()` renders with what has been supplied and returns the URLs that were asked for and not found. `render()` does that for you: it fetches those URLs with `fetch`, supplies them, and captures again until nothing new is asked for. What it could not fetch is left in `missing`.

`data:` URLs need none of this; they are decoded in place.

**Encoding.** A document passed as a string is UTF-8 whatever its markup declares. Passed as bytes, it is decoded the way a file would be: by its byte order mark, its `<meta charset>`, or detection.

## API

```ts
createShotium(options?: {wasm?: Bytes | string | URL, fonts?: Bytes[]}): Promise<Shotium>
```

- `wasm`: the compiled module's bytes or a URL for them. By default `shotium.wasm` is loaded from beside the loader.
- `fonts`: fonts to add before the first capture.

```ts
shotium.addFont(bytes): number
shotium.addResource(url, bytes, contentType?): void
shotium.clearResources(): void
shotium.screenshot(html, options?): {image: Uint8Array, missing: string[]}
shotium.render(html, options?): Promise<{image: Uint8Array, missing: string[]}>
```

`options` are the Node package's [`ScreenshotOptions`](../typescript/README.md) with the same names and defaults: `type`, `quality`, `scale`, `fullPage`, `selector`, `clip`, `omitBackground`, `viewport`, `pageGotoParams`. `file` is the document's URL here, the one relative references resolve against, and nothing is fetched for it; it defaults to `http://localhost/`. The options that name a file system or a network (`path`, `cache`, `headers`, `allowFileAccess`) are rejected. `render()` also takes `fetch`, used instead of the global one.

## Demo

```sh
node apps/wasm/demo/serve.mjs      # http://localhost:8787/demo/
```

The page runs the engine in a Worker. Add fonts from files, or from the computer in a browser that has the Local Font Access API, then render.

## Size

The module is 32.4 MiB, 10.9 MiB with gzip and 8.9 MiB with Brotli. It has not been through a size pass yet: it is linked without `wasm-opt` or LTO.

How the port works, and what it changes in the engine, is in [apps/docs/wasm.md](../docs/wasm.md).
