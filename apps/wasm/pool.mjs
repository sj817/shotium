// Engines in Workers. An engine has one thread and a capture holds it, so in
// a page this keeps the page responsive, and anywhere it is how several
// documents render at once.
import {describeSource, isSource} from './fonts.mjs';

const threads = globalThis.process?.getBuiltinModule?.('node:worker_threads');

// Compiled once and shared: a WebAssembly.Module can be sent to a Worker.
async function compile(wasm) {
  if (wasm instanceof WebAssembly.Module) return wasm;
  if (wasm instanceof ArrayBuffer || ArrayBuffer.isView(wasm)) return WebAssembly.compile(wasm);
  const url = wasm === undefined ? new URL('./dist/shotium.wasm', import.meta.url) :
                                   new URL(wasm, globalThis.location?.href);
  if (url.protocol === 'file:' && threads) {
    return WebAssembly.compile(await process.getBuiltinModule('node:fs/promises').readFile(url));
  }
  const response = await fetch(url);
  if (!response.ok) throw new Error(`shotium: ${url}: ${response.status}`);
  return WebAssembly.compile(await response.arrayBuffer());
}

class Pool {
  #start;
  #sources;
  #maxMemory;
  #workers = new Set();
  #queue = [];
  #closed = false;

  constructor(start, sources, maxMemory) {
    this.#start = start;
    this.#sources = sources;
    this.#maxMemory = maxMemory;
  }

  // Starts one Worker and resolves once its engine has.
  spawn() {
    // Written out twice so that a bundler finds the browser's Worker.
    const worker = threads ? new threads.Worker(new URL('./worker.mjs', import.meta.url)) :
                             new Worker(new URL('./worker.mjs', import.meta.url), {type: 'module'});
    const entry = {worker, job: null, ready: false};
    this.#workers.add(entry);
    return new Promise((resolve, reject) => {
      const lost = (error) => {
        if (!this.#workers.delete(entry)) return;
        worker.terminate();
        if (!entry.ready) {
          reject(error);
          return;
        }
        this.#finish(entry, (job) => job.reject(error));
        this.#replace();
      };
      const receive = (data) => {
        if (data.type === 'ask') {
          this.#answer(entry, data);
          return;
        }
        if (data.type === 'started') {
          entry.ready = true;
          if (threads) worker.unref();
          resolve();
        } else if (data.type === 'failed' && !entry.ready) {
          lost(new Error(data.message));
        } else if (data.type === 'failed') {
          this.#finish(entry, (job) => job.reject(new Error(data.message)));
          if (data.stopped) this.#retire(entry);
        } else {
          this.#finish(entry, (job) => job.resolve(data.result));
          if (data.memory > this.#maxMemory) this.#retire(entry);
        }
        this.#pump();
      };
      if (threads) {
        worker.on('message', receive);
        worker.on('error', lost);
        worker.on('exit', () => lost(new Error('shotium: the worker exited')));
      } else {
        worker.addEventListener('message', (event) => receive(event.data));
        worker.addEventListener('error',
            (event) => lost(new Error(`shotium: the worker failed: ${event.message}`)));
      }
      worker.postMessage(this.#start);
    });
  }

  #finish(entry, settle) {
    const {job} = entry;
    entry.job = null;
    if (!job) return;
    // An idle pool does not keep a Node process running.
    if (threads) entry.worker.unref();
    settle(job);
  }

  // An engine that stopped, or whose memory grew past the limit: WebAssembly
  // memory is only given back with its instance.
  #retire(entry) {
    if (!this.#workers.delete(entry)) return;
    entry.worker.terminate();
    this.#replace();
  }

  #replace() {
    if (this.#closed) return;
    this.spawn().catch((error) => {
      // With no engine left and none startable, waiting would be forever.
      if (this.#workers.size) return;
      for (const job of this.#queue.splice(0)) job.reject(error);
    });
  }

  async #answer(entry, {id, what, index, url}) {
    const {job, worker} = entry;
    let answer;
    const transfer = [];
    try {
      if (what === 'font') {
        const value = await this.#sources[index].load(globalThis.fetch);
        answer = {value: ArrayBuffer.isView(value) ?
            new Uint8Array(value.buffer, value.byteOffset, value.byteLength) : new Uint8Array(value)};
      } else {
        const response = await job.fetch(url);
        const body = await response.arrayBuffer();
        transfer.push(body);
        answer = {value: {
          status: response.status, contentType: response.headers.get('content-type') ?? '', body,
        }};
      }
    } catch (error) {
      answer = {error: String(error?.message ?? error)};
    }
    worker.postMessage({type: 'answer', id, ...answer}, transfer);
  }

  #pump() {
    if (!this.#workers.size) {
      if (!this.#closed && this.#queue.length) this.#replace();
      return;
    }
    for (const entry of this.#workers) {
      if (!this.#queue.length) return;
      if (!entry.ready || entry.job) continue;
      const job = this.#queue.shift();
      try {
        entry.worker.postMessage(job.message);
      } catch (error) {
        job.reject(error);  // Options that cannot be sent to a Worker.
        continue;
      }
      entry.job = job;
      if (threads) entry.worker.ref();
    }
  }

  #submit(method, html, {fetch, ...options} = {}) {
    if (this.#closed) return Promise.reject(new Error('shotium: the pool is closed'));
    return new Promise((resolve, reject) => {
      this.#queue.push({resolve, reject, fetch, message: {type: 'render', method, html, options, fetch: !!fetch}});
      this.#pump();
    });
  }

  render(html, options) {
    return this.#submit('render', html, options);
  }

  renderTiles(html, options) {
    return this.#submit('renderTiles', html, options);
  }

  async close() {
    this.#closed = true;
    const error = new Error('shotium: the pool is closed');
    for (const job of this.#queue.splice(0)) job.reject(error);
    const workers = [...this.#workers];
    this.#workers.clear();
    for (const entry of workers) this.#finish(entry, (job) => job.reject(error));
    await Promise.all(workers.map((entry) => entry.worker.terminate()));
  }
}

function defaultSize() {
  const cores = threads ? process.getBuiltinModule('node:os').availableParallelism() :
                          globalThis.navigator?.hardwareConcurrency ?? 2;
  return Math.max(1, Math.min(4, cores - 1));
}

// Starts `size` engines in Workers over one compiled module.
export async function createPool({size = defaultSize(), wasm, fonts = [], systemFont, maxMemory = 2 ** 30} = {}) {
  if (!Number.isInteger(size) || size < 1) throw new TypeError('shotium: "size" must be a positive integer');
  const sources = [fonts].flat(Infinity).map((font) => {
    if (isSource(font)) return describeSource(font);
    // A copy of exactly the font: a Node Buffer may be a window on a larger one.
    return ArrayBuffer.isView(font) ?
        new Uint8Array(font.buffer, font.byteOffset, font.byteLength).slice() : new Uint8Array(font).slice();
  });
  const start = {
    type: 'start',
    wasm: await compile(wasm),
    systemFont,
    fonts: sources.map((source) => {
      if (source instanceof Uint8Array) return source;
      const {load: _load, ...plain} = source;
      return plain;
    }),
  };
  const pool = new Pool(start, sources, maxMemory);
  try {
    await Promise.all(Array.from({length: size}, () => pool.spawn()));
  } catch (error) {
    await pool.close();
    throw error;
  }
  return pool;
}
