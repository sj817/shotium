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
  /** What the capture cost; for renderTiles(), the last capture's. */
  stats: CaptureStats;
}

export interface Screenshot {
  /** The encoded image. */
  image: Uint8Array;
  /** URLs the document asked for that had not been supplied. */
  missing: string[];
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
   * Adds a font file or collection and returns how many faces it held, each
   * named instance of a variable font counting as one. An instance has no
   * fonts but these; the first one added stands in for a generic family
   * whose font was not added.
   */
  addFont(bytes: Bytes): number;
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

export interface CreateOptions {
  /** The compiled module's bytes, or a URL for them. */
  wasm?: Bytes | string | URL;
  /** Fonts to add before the first capture; the first is the default. */
  fonts?: Bytes[];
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
