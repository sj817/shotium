/** Bytes in any of the forms a host usually has them in. */
export type Bytes = ArrayBuffer | ArrayBufferView;

export interface Clip {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface Viewport {
  /** CSS pixels. Default 1280. */
  width?: number;
  /** CSS pixels. Default 720. */
  height?: number;
}

/**
 * The options of the Node package's `screenshot()`, less the ones that name
 * a file system or a network: `path`, `cache`, `headers`, `allowFileAccess`.
 */
export interface ScreenshotOptions {
  /**
   * The document's URL: what its relative references resolve against.
   * Nothing is fetched for it. Default `http://localhost/`.
   */
  file?: string;
  type?: 'png' | 'jpeg' | 'webp';
  fullPage?: boolean;
  expandViewport?: boolean;
  selector?: string;
  /** 1-100, jpeg and webp only. Default 90. */
  quality?: number;
  /** Device scale factor, 0.01-8. Default 1. */
  scale?: number;
  omitBackground?: boolean;
  pageGotoParams?: {timeout?: number; waitUntil?: 'load' | 'networkidle'};
  clip?: Clip;
  viewport?: Viewport;
}

export interface RenderOptions extends ScreenshotOptions {
  /** Used instead of the global `fetch` for what the document references. */
  fetch?: (url: string) => Promise<Response>;
}

export interface TileOptions {
  /** CSS pixels per tile, at most 32000. The last tile may be shorter. */
  height: number;
}

export interface ScreenshotTilesOptions extends ScreenshotOptions {
  tile: TileOptions;
}

export interface RenderTilesOptions extends ScreenshotTilesOptions {
  /** Used instead of the global `fetch` for what the document references. */
  fetch?: (url: string) => Promise<Response>;
}

/** Milliseconds per phase, as the Node package reports them. */
export interface CaptureTiming {
  /** Always 0 here: the document is passed in, not fetched. */
  fetch: number;
  /** Parse, subresources, style, layout, prepaint, paint. */
  render: number;
  /** Page/frame creation and synchronous document installation. */
  setup: number;
  /** Waiting for parsing, load completion and subresources. */
  wait: number;
  /** Capture selection plus style/layout/lifecycle advancement. */
  lifecycle: number;
  /** Extracting Blink's paint record. */
  paint: number;
  /** Raster-surface preparation and paint-record replay. */
  raster: number;
  encode: number;
  /** Wall clock for the whole capture, so the phases above can be checked. */
  total: number;
}

/** What one capture cost: the Node package's `stats`, the same names. */
export interface CaptureStats {
  /** Every resource the document asked for, itself included. */
  requests: number;
  /** Always 0 here: an instance has no cache. */
  fromCache: number;
  /** Requests that were not answered, including the ones in `missing`. */
  failed: number;
  /** Body bytes the document was given, summed. */
  bytes: number;
  /** The document's own status; 0, as it is not fetched. */
  httpStatus: number;
  /** The document's URL: `file`. */
  finalUrl: string;
  timing: CaptureTiming;
}

/** One tile of a tiles capture. */
export interface ScreenshotTile {
  /** The encoded image. */
  image: Uint8Array;
  /**
   * Where the tile came from, in CSS pixels of the document -- the space
   * `clip` is given in. Consecutive tiles share `x` and `width`, and each
   * starts where the previous one ended.
   */
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface ScreenshotTiles {
  tiles: ScreenshotTile[];
  /** URLs the document asked for that had not been supplied. */
  missing: string[];
  /** As in Screenshot. */
  missingFonts: string[];
  /** What the capture cost; for renderTiles(), the last capture's. */
  stats: CaptureStats;
}

export interface Screenshot {
  /** The encoded image. */
  image: Uint8Array;
  /** URLs the document asked for that had not been supplied. */
  missing: string[];
  /**
   * Declared fonts the document uses that were not loaded: text in them is
   * missing or drawn in another font. After render(), the ones that could not
   * be loaded.
   */
  missingFonts: string[];
  /** What the capture cost; for render(), the last capture's. */
  stats: CaptureStats;
}

/**
 * One engine. Its calls run to completion on the caller's thread. If the
 * module traps -- out of memory, or a path it has no code for -- the call
 * throws and so does every later one: create a new instance.
 */
export interface Shotium {
  /**
   * Adds fonts and returns how many faces they are, each named instance of a
   * variable font counting as one. An instance has no fonts but these; the
   * first one added stands in for a generic family whose font was not added.
   * Bytes are there at once; a FontSource is loaded by render() when a
   * document uses it.
   */
  addFont(font: Font | Font[]): number;
  /** Bytes of memory the instance has. It grows and never shrinks. */
  readonly memory: number;
  /**
   * Supplies what documents reference at `url`. Without a `contentType` it
   * is guessed from the URL's extension.
   */
  addResource(url: string, bytes: Bytes | string, contentType?: string): void;
  clearResources(): void;
  /** Renders with what the instance has been given. Synchronous. */
  screenshot(html: string | Bytes, options?: ScreenshotOptions): Screenshot;
  /**
   * `screenshot()`, fetching what the document turns out to reference and
   * capturing again until nothing new is asked for. `missing` is then what
   * could not be fetched.
   */
  render(html: string | Bytes, options?: RenderOptions): Promise<Screenshot>;
  /**
   * The region in slices of at most `tile.height` CSS pixels, each encoded
   * on its own, in document order, from one load and layout. Synchronous.
   */
  screenshotTiles(html: string | Bytes, options: ScreenshotTilesOptions): ScreenshotTiles;
  /** screenshotTiles(), fetching what the document references as render() does. */
  renderTiles(html: string | Bytes, options: RenderTilesOptions): Promise<ScreenshotTiles>;
}

/** A web font, by the descriptors @font-face gives it. */
export interface WebFont {
  /** The name documents call it by. */
  family: string;
  /** A URL to fetch when the font is used, its bytes, or a function for them. */
  src: string | URL | Bytes | (() => Bytes | Promise<Bytes>);
  /** `400`, `'bold'`, or `'100 900'` for a variable font. Default 400. */
  weight?: number | string;
  style?: string;
  stretch?: string;
  /** `'U+0-FF, U+4E00-9FFF'`: the file is loaded only for these characters. */
  unicodeRange?: string;
  /** Used for `src` instead of render()'s fetch. */
  fetch?: (url: string) => Promise<Response>;
}

/** An installed font, from systemFonts() or localFonts(). */
export interface InstalledFont {
  name: string;
  faces: {index: number; outline: Uint8Array}[];
  load(): Promise<Bytes>;
}

export type FontSource = WebFont | InstalledFont;
/** A TrueType, OpenType, WOFF or WOFF2 file's bytes, or a font to load on demand. */
export type Font = Bytes | FontSource;

/**
 * Node: the fonts installed on this computer, or in `directories`, or just
 * `files`, in order. Reads what choosing among them takes; a font is loaded
 * when a document uses it.
 */
export function systemFonts(options?: {directories?: string | string[]; files?: string[]}): Promise<InstalledFont[]>;

/**
 * Browser: the fonts installed on this computer, all or some `families`, in
 * order. Chromium only, from a page, after a click; the user is asked.
 */
export function localFonts(options?: {families?: string | string[]}): Promise<InstalledFont[]>;

/**
 * The fonts a stylesheet's @font-face rules describe: Google Fonts, Fontsource
 * or your own. `css` is the stylesheet's URL, or its text, with `base` for the
 * URLs in it.
 */
export function fontsFromCSS(css: string | URL, options?: {
  base?: string | URL;
  fetch?: (url: string) => Promise<Response>;
}): Promise<WebFont[]>;

export interface CreateOptions {
  /** The compiled module's bytes, a URL for them, or the module. */
  wasm?: Bytes | string | URL | WebAssembly.Module;
  /** Fonts to add before the first capture; the first is the default. */
  fonts?: Font | (Font | Font[])[];
  /**
   * The family CSS `system-ui` means, as a desktop's interface font does for
   * a native engine: `'Segoe UI'` renders like Windows. Unset, `system-ui`
   * matches nothing and the rest of the declared stack decides.
   */
  systemFont?: string;
}

/**
 * Loads the module and starts the engine. Blink starts once per instance, so
 * keep the result and reuse it.
 */
export function createShotium(options?: CreateOptions): Promise<Shotium>;

export interface PoolOptions extends CreateOptions {
  /** How many Workers. Default: one less than the cores, at most 4. */
  size?: number;
  /**
   * An engine whose memory passes this many bytes is replaced after its
   * capture, which is the only way to give the memory back. Default 1 GiB.
   */
  maxMemory?: number;
}

/**
 * Engines in Workers: the caller's thread stays free, and `size` documents
 * render at once. An engine that stops fails its own render and is replaced.
 * In Node an idle pool does not keep the process running.
 */
export interface ShotiumPool {
  render(html: string | Bytes, options?: RenderOptions): Promise<Screenshot>;
  renderTiles(html: string | Bytes, options: RenderTilesOptions): Promise<ScreenshotTiles>;
  /** Stops the Workers. Renders not finished are rejected. */
  close(): Promise<void>;
}

export function createPool(options?: PoolOptions): Promise<ShotiumPool>;
