// Fonts an instance knows about and loads only when a document uses them.
//
// A source is one of two things. A web font is described the way @font-face
// describes it, and the engine treats it as one. A whole font -- a file on
// this computer -- is described by its own tables: everything but the glyphs
// is read ahead, a small part of the file, and the engine picks among those
// outlines exactly as it would among the files.

const TTC = 0x74746366;  // 'ttcf'
const SFNT = new Set([0x00010000, 0x4f54544f, 0x74727565]);  // TrueType, 'OTTO', 'true'

// What choosing a font reads: names, style, metrics, the character map and
// the named instances. Not what drawing or measuring with it needs.
const OUTLINE_TABLES = new Set(
    ['head', 'hhea', 'maxp', 'name', 'OS/2', 'cmap', 'fvar', 'avar', 'STAT', 'post']);
// 'post' is kept for its fixed-pitch flag; the glyph names after it are not.
const POST_HEADER = 32;

const view = (bytes) => new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);

// The outline of every face in a font file, through `read(offset, length)`.
// Null if it is not a TrueType or OpenType file.
async function readOutlines(read) {
  const start = await read(0, 12);
  if (start.length < 12) return null;
  const tag = view(start).getUint32(0);
  let offsets = [0];
  if (tag === TTC) {
    const count = view(start).getUint32(8);
    if (count > 256) return null;
    const list = view(await read(12, count * 4));
    offsets = Array.from({length: count}, (_, index) => list.getUint32(index * 4));
  } else if (!SFNT.has(tag)) {
    return null;
  }
  const faces = [];
  for (const [index, offset] of offsets.entries()) {
    const header = await read(offset, 12);
    const count = view(header).getUint16(4);
    const directory = await read(offset + 12, count * 16);
    const entries = view(directory);
    const tables = [];
    for (let at = 0; at < count * 16; at += 16) {
      const name = String.fromCharCode(...directory.subarray(at, at + 4));
      if (!OUTLINE_TABLES.has(name)) continue;
      const length = entries.getUint32(at + 12);
      tables.push({
        tag: entries.getUint32(at),
        from: entries.getUint32(at + 8),
        length: name === 'post' ? Math.min(length, POST_HEADER) : length,
      });
    }
    const bodies = await Promise.all(tables.map((table) => read(table.from, table.length)));
    let size = 12 + tables.length * 16;
    const places = bodies.map((body) => {
      const place = size;
      size += (body.length + 3) & ~3;
      return place;
    });
    const outline = new Uint8Array(size);
    const out = view(outline);
    out.setUint32(0, view(header).getUint32(0));
    out.setUint16(4, tables.length);
    for (const [i, table] of tables.entries()) {
      out.setUint32(12 + i * 16, table.tag);
      out.setUint32(12 + i * 16 + 8, places[i]);
      out.setUint32(12 + i * 16 + 12, bodies[i].length);
      outline.set(bodies[i], places[i]);
    }
    faces.push({index, outline});
  }
  return faces;
}

// Runs `work` over `items`, a few at a time, keeping their order.
async function mapLimited(items, limit, work) {
  const results = new Array(items.length);
  let next = 0;
  await Promise.all(Array.from({length: Math.min(limit, items.length)}, async () => {
    while (next < items.length) {
      const index = next++;
      results[index] = await work(items[index]);
    }
  }));
  return results;
}

// The first font declared is an instance's default, so what a desktop falls
// back to comes first.
const DEFAULTS = {
  win32: ['times.ttf', 'timesbd.ttf', 'timesi.ttf', 'timesbi.ttf'],
  darwin: ['times.ttc', 'times new roman.ttf'],
  linux: ['dejavusans.ttf', 'liberationsans-regular.ttf', 'notosans-regular.ttf'],
};

// Node: the fonts installed on this computer, or those in `directories`, or
// just `files`, which are declared in the order given.
export async function systemFonts({directories, files} = {}) {
  const builtin = globalThis.process?.getBuiltinModule;
  if (!builtin) {
    throw new Error('shotium: systemFonts() needs Node 20.16, 22.3 or later; a browser has localFonts()');
  }
  const fs = builtin('node:fs/promises');
  const path = builtin('node:path');
  const home = builtin('node:os').homedir();
  const {platform, env} = process;
  const listed = files !== undefined;
  if (directories === undefined && !listed) {
    if (platform === 'win32') {
      directories = [
        path.join(env.SystemRoot ?? 'C:\\Windows', 'Fonts'),
        path.join(env.LOCALAPPDATA ?? path.join(home, 'AppData/Local'), 'Microsoft/Windows/Fonts'),
      ];
    } else if (platform === 'darwin') {
      directories = ['/System/Library/Fonts', '/Library/Fonts', path.join(home, 'Library/Fonts')];
    } else {
      directories = ['/usr/share/fonts', '/usr/local/share/fonts',
                     path.join(home, '.local/share/fonts'), path.join(home, '.fonts')];
    }
  }
  files = [...files ?? []];
  for (const directory of [].concat(directories ?? [])) {
    let names;
    try {
      names = await fs.readdir(directory, {recursive: true});
    } catch (error) {
      if (error.code === 'ENOENT') continue;
      throw error;
    }
    files.push(...names.filter((name) => /\.(ttf|otf|ttc|otc)$/i.test(name)).sort()
        .map((name) => path.join(directory, name)));
  }
  const defaults = DEFAULTS[platform] ?? DEFAULTS.linux;
  const rank = (file) => {
    const index = defaults.indexOf(path.basename(file).toLowerCase());
    return index < 0 ? defaults.length : index;
  };
  if (!listed) files.sort((a, b) => rank(a) - rank(b));
  const sources = await mapLimited(files, 16, async (file) => {
    let handle;
    try {
      handle = await fs.open(file);
      const faces = await readOutlines(async (offset, length) => {
        const bytes = new Uint8Array(length);
        const {bytesRead} = await handle.read(bytes, 0, length, offset);
        return bytes.subarray(0, bytesRead);
      });
      return faces?.length ? {name: file, faces, load: () => fs.readFile(file)} : null;
    } catch {
      return null;  // One damaged file is not a reason to have no fonts.
    } finally {
      await handle?.close();
    }
  });
  return sources.filter(Boolean);
}

// Browser: the fonts installed on this computer, through the Local Font
// Access API. It asks the user, from a page and after a click; Chromium only.
export async function localFonts({families} = {}) {
  if (!globalThis.queryLocalFonts) {
    throw new Error('shotium: this browser has no Local Font Access API, or this is not a page');
  }
  let fonts = await globalThis.queryLocalFonts();
  if (families) {
    const order = [].concat(families).map((family) => family.toLowerCase());
    const rank = (font) => order.indexOf(font.family.toLowerCase());
    fonts = fonts.filter((font) => rank(font) >= 0).sort((a, b) => rank(a) - rank(b));
  }
  const sources = await mapLimited(fonts, 8, async (font) => {
    try {
      const blob = await font.blob();
      const faces = await readOutlines(async (offset, length) =>
          new Uint8Array(await blob.slice(offset, offset + length).arrayBuffer()));
      return faces?.length ? {name: font.fullName, faces, load: () => blob.arrayBuffer()} : null;
    } catch {
      return null;
    }
  });
  return sources.filter(Boolean);
}

const FORMAT = /^(woff2?|truetype|opentype|collection)(-variations)?$/i;

// The first url() of a `src` descriptor in a format this engine reads.
function firstUrl(src) {
  const item = /url\(\s*(?:"([^"]*)"|'([^']*)'|([^)\s]*))\s*\)(?:\s*format\(\s*["']?([\w-]+)["']?[^)]*\))?/gi;
  for (const [, double, single, bare, format] of src.matchAll(item)) {
    if (!format || FORMAT.test(format)) return double ?? single ?? bare;
  }
  return null;
}

// The fonts a stylesheet's @font-face rules describe: Google Fonts, Fontsource
// or your own. `css` is the stylesheet's URL, or its text, with `base` for the
// URLs in it.
export async function fontsFromCSS(css, {base, fetch = globalThis.fetch} = {}) {
  let text = String(css);
  if (!text.includes('{')) {
    const url = new URL(text, base ?? globalThis.location?.href).href;
    const response = await fetch(url);
    if (!response.ok) throw new Error(`shotium: ${url}: ${response.status}`);
    text = await response.text();
    base = url;
  }
  const sources = [];
  for (const [, body] of text.replace(/\/\*[\s\S]*?\*\//g, '').matchAll(/@font-face\s*\{([^}]*)\}/gi)) {
    const rule = {};
    // A data: URL has semicolons of its own; one inside brackets or quotes
    // ends nothing.
    for (const [, name, value] of body.matchAll(/([\w-]+)\s*:\s*((?:\([^)]*\)|"[^"]*"|'[^']*'|[^;("'])+)/g)) {
      rule[name.toLowerCase()] = value.trim();
    }
    const url = rule.src && firstUrl(rule.src);
    if (!url || !rule['font-family']) continue;
    sources.push({
      family: rule['font-family'].replace(/^(["'])(.*)\1$/, '$2'),
      src: base ? new URL(url, base).href : url,
      weight: rule['font-weight'],
      style: rule['font-style'],
      stretch: rule['font-stretch'],
      unicodeRange: rule['unicode-range'],
      fetch,
    });
  }
  if (!sources.length) throw new Error('shotium: that stylesheet has no @font-face rule with a url()');
  return sources;
}

// Whether a value is a source, not bytes.
export function isSource(value) {
  return value !== null && typeof value === 'object' &&
      (typeof value.load === 'function' || value.src !== undefined);
}

// 'U+0-FF, U+4??' as first and last code points, flat.
function parseRanges(text) {
  const ranges = [];
  for (const part of String(text ?? '').split(',').map((item) => item.trim()).filter(Boolean)) {
    const match = /^U\+([0-9a-f?]{1,6})(?:-([0-9a-f]{1,6}))?$/i.exec(part);
    if (!match) throw new TypeError(`shotium: "${part}" is not a unicode-range`);
    ranges.push(parseInt(match[1].replaceAll('?', '0'), 16),
                parseInt(match[2] ?? match[1].replaceAll('?', 'f'), 16));
  }
  return ranges;
}

function parseWeight(value) {
  const words = {normal: 400, bold: 700};
  const weights = String(value ?? 400).trim().split(/\s+/).map((word) => words[word] ?? Number(word));
  if (weights.length > 2 || weights.some((weight) => !(weight >= 1 && weight <= 1000))) {
    throw new TypeError(`shotium: "${value}" is not a font weight`);
  }
  return [Math.min(...weights), Math.max(...weights)];
}

function cssString(value) {
  return `"${String(value).replace(/[\\"\n\r\f]/g, (c) => `\\${c.charCodeAt(0).toString(16)} `)}"`;
}

// What the engine needs of a source: `name` with `faces` or `descriptor`,
// plain data a Worker can be sent, and `load`, a function that cannot be.
export function describeSource(source) {
  if (source.faces || source.descriptor) return source;
  const {family, src} = source;
  if (!family) throw new TypeError('shotium: a font with "src" needs the "family" documents call it by');
  const style = String(source.style ?? 'normal');
  const stretch = String(source.stretch ?? 'normal');
  if (!/^[\w\s.%+-]+$/.test(style) || !/^[\w\s.%+-]+$/.test(stretch)) {
    throw new TypeError('shotium: a font\'s "style" and "stretch" are CSS descriptor values');
  }
  const ranges = parseRanges(source.unicodeRange);
  const [minWeight, maxWeight] = parseWeight(source.weight);
  const pairs = [];
  for (let i = 0; i < ranges.length; i += 2) {
    pairs.push(`U+${ranges[i].toString(16)}-${ranges[i + 1].toString(16)}`);
  }
  const css = `font-family:${cssString(family)};font-weight:${minWeight} ${maxWeight};` +
      `font-style:${style};font-stretch:${stretch}` +
      (pairs.length ? `;unicode-range:${pairs.join(',')}` : '');
  const remote = typeof src === 'string' || src instanceof URL;
  return {
    name: remote ? `${family} (${src})` : String(family),
    descriptor: {
      family: String(family), css, minWeight, maxWeight, ranges,
      italic: /^(italic|oblique)/.test(style),
    },
    load: async (fetcher) => {
      if (typeof src === 'function') return src();
      if (!remote) return src;
      const response = await (source.fetch ?? fetcher ?? globalThis.fetch)(String(src));
      if (!response.ok) throw new Error(String(response.status));
      return response.arrayBuffer();
    },
  };
}
