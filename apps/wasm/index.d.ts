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

export interface Screenshot {
  /** The encoded image. */
  image: Uint8Array;
  /** URLs the document asked for that had not been supplied. */
  missing: string[];
}

export interface Shotium {
  /**
   * Adds a font file or collection and returns how many faces it held. An
   * instance has no fonts but these; the first one added is what a generic
   * family falls back to.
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
}

export interface CreateOptions {
  /** The compiled module's bytes, or a URL for them. */
  wasm?: Bytes | string | URL;
  /** Fonts to add before the first capture; the first is the default. */
  fonts?: Bytes[];
}

/**
 * Loads the module and starts the engine. Blink starts once per instance, so
 * keep the result and reuse it.
 */
export function createShotium(options?: CreateOptions): Promise<Shotium>;
