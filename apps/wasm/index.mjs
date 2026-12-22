// shotium as WebAssembly: the same engine, for a host that cannot load a
// native binary. It runs in a Worker, in Node, and anywhere else that has
// WebAssembly and nothing more: one thread, no SharedArrayBuffer.
//
// An instance has no system fonts and no network. Tell it what fonts there
// are, and render() loads the ones a document uses as it fetches what the
// document references. Or hand it everything with addFont() and addResource()
// and call screenshot().

import createModule from './dist/shotium.mjs';
import {describeSource, isSource} from './fonts.mjs';

export {fontsFromCSS, localFonts, systemFonts} from './fonts.mjs';
export {createPool} from './pool.mjs';

const encoder = new TextEncoder();

// How many times render() will capture again for what the previous capture
// discovered: a stylesheet names a font, which is only asked for once the
// stylesheet has arrived.
const MAX_ROUNDS = 12;

// Where the engine asks for a declared web font: this, then its slot.
// shot_wasm_resources.h has the same prefix.
const FONT_URL = 'https://fonts.shotium.invalid/';

// On a result, for render(): the slots of the fonts that capture lacked.
const NEEDS = Symbol('needs');

// One SIMD instruction in a module. Without SIMD the engine fails to compile,
// with a message about a byte offset.
const SIMD = new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 123, 3, 2, 1, 0, 10, 10, 1, 8, 0, 65, 0, 253, 15, 253, 98, 11,
]);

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
  // The fonts declared, by slot, and each load once started.
  #declared = [];
  #loads = new Map();
  #families = new Map();
  #userStyle = '';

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

  // Bytes of memory the instance has. It grows and never shrinks.
  get memory() {
    return this.#module.HEAPU8.length;
  }

  // Adds a font. Bytes -- a file or collection, WOFF and WOFF2 included --
  // are there at once; a source is loaded by render() when a document uses
  // it; an array is each of its fonts. Returns how many faces that is, a
  // variable font counting each named instance.
  addFont(font) {
    if (Array.isArray(font)) return font.reduce((faces, one) => faces + this.addFont(one), 0);
    return isSource(font) ? this.#declare(describeSource(font)) : this.#addBytes(font);
  }

  #declare(source) {
    const slot = this.#declared.push(source) - 1;
    if (source.faces) {
      return source.faces.reduce((total, {index, outline}) => total + this.#call((module) =>
          this.#with(module, outline, (pointer, length) =>
              module._shotium_declare_font(slot, index, pointer, length))), 0);
    }
    const {family, css, minWeight, maxWeight, italic, ranges} = source.descriptor;
    const key = family.toLowerCase();
    if (!this.#families.has(key)) this.#families.set(key, this.#families.size);
    this.#userStyle += `@font-face{${css};src:url(${FONT_URL}${slot})}\n`;
    this.#call((module) => {
      this.#with(module, toBytes(new Uint32Array(ranges), 'a range'), (pointer) =>
          module._shotium_declare_web_font(
              slot, this.#families.get(key), minWeight, maxWeight, italic ? 1 : 0, pointer, ranges.length));
      this.#with(module, encoder.encode(this.#userStyle), (pointer, length) =>
          module._shotium_set_user_style(pointer, length));
    });
    return 1;
  }

  #addBytes(bytes) {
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
      const wanted = [];
      for (let index = 0; index < module._shotium_wanted_font_count(); index++) {
        wanted.push(module._shotium_wanted_font(index));
      }
      // A web font a document names is asked for as a resource. It is not one
      // to the caller, who declared a font.
      const named = missing.filter((url) => url.startsWith(FONT_URL))
          .map((url) => Number(url.slice(FONT_URL.length)));
      const stats = JSON.parse(module.UTF8ToString(module._shotium_stats()));
      const result = {
        ...read(module),
        missing: missing.filter((url) => !url.startsWith(FONT_URL)),
        missingFonts: [...new Set([...wanted, ...named])].map((slot) => this.#declared[slot].name),
        stats,
      };
      Object.defineProperty(result, NEEDS, {value: {wanted, named}});
      return result;
    });
  }

  // Renders `html` with what the instance has been given. Returns the encoded
  // image, the URLs the document asked for that had not been supplied, the
  // declared fonts it uses that are not loaded -- their text is missing or in
  // another font -- and the capture's statistics: the Node package's `stats`, the same names.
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

  // Loads a declared font once, however many captures ask for it: under its
  // URL for documents that name it, or for the engine to fall back on.
  // Resolves to whether it is there.
  #loadFont(slot, named, fetcher) {
    const key = named ? `url ${slot}` : slot;
    if (!this.#loads.has(key)) {
      const {load, faces} = this.#declared[slot];
      this.#loads.set(key, (async () => {
        try {
          const bytes = toBytes(await load(fetcher), 'a font');
          if (named) {
            this.addResource(FONT_URL + slot, bytes);
          } else if (!this.#call((module) => this.#with(module, bytes, (pointer, length) =>
              module._shotium_load_font(slot, pointer, length)))) {
            throw new Error('those bytes are not that font');
          }
          return true;
        } catch (error) {
          if (this.#failure) throw error;
          // An installed font that cannot be read is as good as absent, and
          // staying declared it would draw nothing. A web font may be there
          // next time: a later render() asks again.
          if (faces) this.#call((module) => module._shotium_drop_font(slot));
          this.#loads.delete(key);
          return false;
        }
      })());
    }
    return this.#loads.get(key);
  }

  async #fetchAndCapture(html, options, capture) {
    const fetcher = options.fetch ?? globalThis.fetch;
    const failed = new Set();
    const lost = new Set();
    // Brings what a capture lacked; false when there is nothing new to bring.
    const supply = async (result) => {
      const urls = fetcher ? result.missing.filter((url) => !failed.has(url)) : [];
      const {wanted, named} = result[NEEDS];
      const fonts = [...wanted.map((slot) => [slot, false]), ...named.map((slot) => [slot, true])]
          .filter(([slot]) => !failed.has(slot));
      if (!urls.length && !fonts.length) return false;
      await Promise.all([
        ...urls.map(async (url) => {
          try {
            const response = await fetcher(url);
            if (!response.ok) throw new Error(String(response.status));
            this.addResource(url, await response.arrayBuffer(),
                response.headers.get('content-type') ?? '');
          } catch (error) {
            if (this.#failure) throw error;
            failed.add(url);
          }
        }),
        ...fonts.map(async ([slot, isNamed]) => {
          if (await this.#loadFont(slot, isNamed, fetcher)) return;
          failed.add(slot);
          lost.add(this.#declared[slot].name);
        }),
      ]);
      return true;
    };
    for (let round = 0; round < MAX_ROUNDS; round++) {
      if (!await supply(this.#run('_shotium_probe', html, options, () => ({})))) break;
    }
    let result;
    for (let round = 0; round < MAX_ROUNDS; round++) {
      result = capture();
      if (!await supply(result)) break;
    }
    result.missingFonts = [...new Set([...result.missingFonts, ...lost])];
    return result;
  }
}

// Loads the module and starts the engine. `wasm` is the compiled module's
// bytes, a URL for them or a WebAssembly.Module; by default shotium.wasm is fetched from beside the
// loader. `systemFont` is the family CSS `system-ui` means. Blink starts once
// per instance, so keep the result and reuse it.
export async function createShotium({wasm, fonts = [], systemFont} = {}) {
  if (!WebAssembly.validate(SIMD)) {
    throw new Error('shotium: this host has no WebAssembly SIMD, which the engine needs: ' +
        'Chrome or Edge 91, Firefox 89, Safari 16.4, Node 16.4 or later');
  }
  const settings = {};
  if (wasm instanceof WebAssembly.Module) {
    settings.instantiateWasm = (imports, done) => {
      WebAssembly.instantiate(wasm, imports).then((instance) => done(instance, wasm));
      return {};
    };
  } else if (wasm instanceof ArrayBuffer || ArrayBuffer.isView(wasm)) {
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
  shotium.addFont([fonts].flat(Infinity));
  return shotium;
}
