// shotium as WebAssembly: the same engine, for a host that cannot load a
// native binary. It runs in a Worker, in Node, and anywhere else that has
// WebAssembly and nothing more: one thread, no SharedArrayBuffer.
//
// An instance has no system fonts and no network. Give it fonts with
// addFont(); give it what a document references with addResource(), or let
// render() fetch those for you.

import createModule from './dist/shotium.mjs';

const encoder = new TextEncoder();

// How many times render() will capture again for resources the previous
// capture discovered: a stylesheet names a font, which is only asked for once
// the stylesheet has arrived.
const MAX_ROUNDS = 6;

function toBytes(value, what) {
  if (typeof value === 'string') return encoder.encode(value);
  if (value instanceof Uint8Array) return value;
  if (value instanceof ArrayBuffer) return new Uint8Array(value);
  if (ArrayBuffer.isView(value)) {
    return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
  }
  throw new TypeError(`shotium: ${what} must be a string, an ArrayBuffer or a typed array`);
}

// The request the engine takes: ScreenshotOptions with the viewport flattened,
// as the Node package sends it. `file` is the document's URL here, the one its
// relative references resolve against; nothing is fetched for it.
function toRequest(options) {
  const {viewport, fetch: _fetch, ...request} = options;
  for (const key of ['path', 'cache', 'headers', 'allowFileAccess']) {
    if (request[key] !== undefined) {
      throw new TypeError(`shotium: "${key}" has no meaning in WebAssembly`);
    }
  }
  request.file ??= 'http://localhost/';
  if (viewport) {
    if (viewport.width !== undefined) request.width = viewport.width;
    if (viewport.height !== undefined) request.height = viewport.height;
  }
  return encoder.encode(JSON.stringify(request));
}

// A string is UTF-8 by the time it reaches the engine, whatever charset its
// markup declares or omits, and a byte order mark says so ahead of any
// <meta>. Bytes are left to speak for themselves, as a file would be.
function toDocument(html) {
  if (typeof html !== 'string') return toBytes(html, 'the document');
  const text = encoder.encode(html);
  const bytes = new Uint8Array(text.length + 3);
  bytes.set([0xef, 0xbb, 0xbf]);
  bytes.set(text, 3);
  return bytes;
}

class Shotium {
  #module;

  constructor(module) {
    this.#module = module;
  }

  // Copies `bytes` into the instance, runs `use(pointer, length)`, frees them.
  #with(bytes, use) {
    const module = this.#module;
    const pointer = module._malloc(bytes.length || 1);
    try {
      module.HEAPU8.set(bytes, pointer);
      return use(pointer, bytes.length);
    } finally {
      module._free(pointer);
    }
  }

  // Adds a font file or collection. Returns how many faces it held; the first
  // font added is the one a generic family falls back to.
  addFont(bytes) {
    const faces = this.#with(toBytes(bytes, 'a font'),
        (pointer, length) => this.#module._shotium_add_font(pointer, length));
    if (!faces) throw new Error('shotium: those bytes are not a font');
    return faces;
  }

  // Supplies what documents reference at `url`. `contentType` is the header
  // it would be served with; without one it is guessed from the URL.
  addResource(url, bytes, contentType = '') {
    const module = this.#module;
    this.#with(encoder.encode(String(url)), (urlPointer, urlLength) =>
        this.#with(encoder.encode(contentType), (typePointer, typeLength) =>
            this.#with(toBytes(bytes, 'a resource'), (pointer, length) =>
                module._shotium_add_resource(
                    urlPointer, urlLength, typePointer, typeLength, pointer, length))));
  }

  clearResources() {
    this.#module._shotium_clear_resources();
  }

  // Renders `html` with what the instance has been given. Returns the encoded
  // image and the URLs the document asked for that had not been supplied.
  screenshot(html, options = {}) {
    const module = this.#module;
    const code = this.#with(toRequest(options), (request, requestLength) =>
        this.#with(toDocument(html), (document, documentLength) =>
            module._shotium_capture(request, requestLength, document, documentLength)));
    if (code !== 0) {
      throw new Error(`shotium: ${module.UTF8ToString(module._shotium_error())}`);
    }
    const data = module._shotium_image_data();
    const image = module.HEAPU8.slice(data, data + module._shotium_image_size());
    const missing = [];
    for (let index = 0; index < module._shotium_missing_count(); index++) {
      missing.push(module.UTF8ToString(module._shotium_missing_url(index)));
    }
    return {image, missing};
  }

  // screenshot(), fetching what the document turns out to need and capturing
  // again until nothing new is asked for. `options.fetch` replaces the global
  // fetch. A resource that cannot be fetched stays in `missing` and the image
  // is returned without it, as a browser leaves a broken image.
  async render(html, options = {}) {
    const fetcher = options.fetch ?? globalThis.fetch;
    const failed = new Set();
    let result;
    for (let round = 0; round < MAX_ROUNDS; round++) {
      result = this.screenshot(html, options);
      const wanted = result.missing.filter((url) => !failed.has(url));
      if (!wanted.length || !fetcher) break;
      await Promise.all(wanted.map(async (url) => {
        try {
          const response = await fetcher(url);
          if (!response.ok) throw new Error(String(response.status));
          this.addResource(url, await response.arrayBuffer(),
              response.headers.get('content-type') ?? '');
        } catch {
          failed.add(url);
        }
      }));
    }
    return result;
  }
}

// Loads the module and starts the engine. `wasm` is the compiled module's
// bytes or a URL for them; by default shotium.wasm is fetched from beside the
// loader. Blink starts once per instance, so keep the result and reuse it.
export async function createShotium({wasm, fonts = []} = {}) {
  const settings = {};
  if (wasm instanceof ArrayBuffer || ArrayBuffer.isView(wasm)) {
    settings.wasmBinary = wasm;
  } else if (wasm !== undefined) {
    settings.locateFile = () => String(wasm);
  }
  const module = await createModule(settings);
  if (module._shotium_start() !== 0) {
    throw new Error(`shotium: ${module.UTF8ToString(module._shotium_error())}`);
  }
  const shotium = new Shotium(module);
  for (const font of fonts) shotium.addFont(font);
  return shotium;
}
