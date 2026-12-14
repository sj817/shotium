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
  // Set once the module has trapped or aborted: its memory is in whatever
  // state the failure left, so nothing more is asked of it.
  #failure = null;

  constructor(module) {
    this.#module = module;
  }

  // Calls into the module. A WebAssembly trap -- an abort from a path the
  // module has no implementation for, running out of memory -- ends the
  // instance; the error says so, and so does every call after it.
  #call(fn) {
    if (this.#failure) {
      throw new Error(`shotium: this instance stopped (${this.#failure}); create a new one`);
    }
    try {
      return fn(this.#module);
    } catch (error) {
      if (error instanceof WebAssembly.RuntimeError) {
        this.#failure = error.message;
        throw new Error(`shotium: the engine stopped (${error.message}); create a new instance`, {cause: error});
      }
      throw error;
    }
  }

  // Copies `bytes` into the instance, runs `use(pointer, length)`, frees them.
  // Pointers come back from the module as signed 32-bit numbers; the module
  // can address 4 GB, so each is read back as unsigned (>>> 0).
  #with(module, bytes, use) {
    const pointer = module._malloc(bytes.length || 1) >>> 0;
    try {
      module.HEAPU8.set(bytes, pointer);
      return use(pointer, bytes.length);
    } finally {
      module._free(pointer);
    }
  }

  // Adds a font file or collection. Returns how many faces it held, a
  // variable font counting each named instance.
  addFont(bytes) {
    const faces = this.#call((module) => this.#with(module, toBytes(bytes, 'a font'),
        (pointer, length) => module._shotium_add_font(pointer, length)));
    if (!faces) throw new Error('shotium: those bytes are not a font');
    return faces;
  }

  // Supplies what documents reference at `url`. `contentType` is the header
  // it would be served with; without one it is guessed from the URL.
  addResource(url, bytes, contentType = '') {
    const data = toBytes(bytes, 'a resource');
    this.#call((module) =>
        this.#with(module, encoder.encode(String(url)), (urlPointer, urlLength) =>
            this.#with(module, encoder.encode(contentType), (typePointer, typeLength) =>
                this.#with(module, data, (pointer, length) =>
                    module._shotium_add_resource(
                        urlPointer, urlLength, typePointer, typeLength, pointer, length)))));
  }

  clearResources() {
    this.#call((module) => module._shotium_clear_resources());
  }

  // Runs one engine entry (capture or probe) on a document, then `read`s the
  // result out of the module before anything else can call into it.
  #run(entry, html, options, read) {
    const request = toRequest(options);
    const document = toDocument(html);
    return this.#call((module) => {
      const code = this.#with(module, request, (requestPointer, requestLength) =>
          this.#with(module, document, (documentPointer, documentLength) =>
              module[entry](requestPointer, requestLength, documentPointer, documentLength)));
      if (code !== 0) {
        throw new Error(`shotium: ${module.UTF8ToString(module._shotium_error())}`);
      }
      const missing = [];
      for (let index = 0; index < module._shotium_missing_count(); index++) {
        missing.push(module.UTF8ToString(module._shotium_missing_url(index)));
      }
      const stats = JSON.parse(module.UTF8ToString(module._shotium_stats()));
      return {...read(module), missing, stats};
    });
  }

  // Renders `html` with what the instance has been given. Returns the encoded
  // image, the URLs the document asked for that had not been supplied, and
  // the capture's statistics: the Node package's `stats`, the same names.
  screenshot(html, options = {}) {
    if (options.tile !== undefined) {
      throw new TypeError('shotium: a request with "tile" is answered by screenshotTiles()');
    }
    return this.#run('_shotium_capture', html, options, (module) => {
      const data = module._shotium_image_data() >>> 0;
      return {image: module.HEAPU8.slice(data, data + (module._shotium_image_size() >>> 0))};
    });
  }

  // The region in slices of at most `options.tile.height` CSS pixels, each
  // encoded on its own, in document order, from one load and layout: the
  // Node package's screenshotTiles().
  screenshotTiles(html, options = {}) {
    if (!(options.tile?.height > 0)) {
      throw new TypeError('shotium: screenshotTiles() needs tile.height');
    }
    return this.#run('_shotium_capture', html, options, (module) => {
      const tiles = [];
      const region = module._malloc(16) >>> 0;
      try {
        for (let index = 0; index < module._shotium_tile_count(); index++) {
          module._shotium_tile_region(index, region);
          const [x, y, width, height] = new Int32Array(module.HEAPU8.buffer, region, 4);
          const data = module._shotium_tile_data(index) >>> 0;
          const image = module.HEAPU8.slice(data, data + (module._shotium_tile_size(index) >>> 0));
          tiles.push({x, y, width, height, image});
        }
      } finally {
        module._free(region);
      }
      return {tiles};
    });
  }

  // screenshot(), fetching what the document turns out to need and capturing
  // again until nothing new is asked for. `options.fetch` replaces the global
  // fetch. A resource that cannot be fetched stays in `missing` and the image
  // is returned without it, as a browser leaves a broken image.
  //
  // The rounds that only find out what is missing stop once the document is
  // laid out, without drawing it; the image is made once everything found
  // has been supplied, and again only if that capture asks for more.
  render(html, options = {}) {
    return this.#fetchAndCapture(html, options, () => this.screenshot(html, options));
  }

  // screenshotTiles() with render()'s fetching.
  renderTiles(html, options = {}) {
    return this.#fetchAndCapture(html, options, () => this.screenshotTiles(html, options));
  }

  async #fetchAndCapture(html, options, capture) {
    const fetcher = options.fetch ?? globalThis.fetch;
    const failed = new Set();
    const supply = async (missing) => {
      const wanted = missing.filter((url) => !failed.has(url));
      if (!wanted.length || !fetcher) return false;
      await Promise.all(wanted.map(async (url) => {
        try {
          const response = await fetcher(url);
          if (!response.ok) throw new Error(String(response.status));
          this.addResource(url, await response.arrayBuffer(),
              response.headers.get('content-type') ?? '');
        } catch (error) {
          if (this.#failure) throw error;
          failed.add(url);
        }
      }));
      return true;
    };
    for (let round = 0; round < MAX_ROUNDS; round++) {
      const {missing} = this.#run('_shotium_probe', html, options, () => ({}));
      if (!await supply(missing)) break;
    }
    let result;
    for (let round = 0; round < MAX_ROUNDS; round++) {
      result = capture();
      if (!await supply(result.missing)) break;
    }
    return result;
  }
}

// Loads the module and starts the engine. `wasm` is the compiled module's
// bytes or a URL for them; by default shotium.wasm is fetched from beside the
// loader. `systemFont` is the family CSS `system-ui` means. Blink starts once
// per instance, so keep the result and reuse it.
export async function createShotium({wasm, fonts = [], systemFont} = {}) {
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
  if (systemFont !== undefined) {
    const name = encoder.encode(String(systemFont));
    const pointer = module._malloc(name.length || 1) >>> 0;
    module.HEAPU8.set(name, pointer);
    module._shotium_set_system_font(pointer, name.length);
    module._free(pointer);
  }
  for (const font of fonts) shotium.addFont(font);
  return shotium;
}
