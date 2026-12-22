// One engine in a Worker: the far end of pool.mjs, in a browser and in Node.
import {createShotium} from './index.mjs';

const port = globalThis.process?.getBuiltinModule?.('node:worker_threads')?.parentPort ?? globalThis;

// What only the pool's side can do: call the fetch and the font loaders it
// was given, which are functions and cannot be sent here.
const questions = new Map();
let asked = 0;
function ask(question) {
  return new Promise((resolve, reject) => {
    questions.set(++asked, {resolve, reject});
    port.postMessage({type: 'ask', id: asked, ...question});
  });
}

let shotium;

async function handle(data) {
  if (data.type === 'answer') {
    const {resolve, reject} = questions.get(data.id);
    questions.delete(data.id);
    if (data.error === undefined) resolve(data.value);
    else reject(new Error(data.error));
    return;
  }
  try {
    if (data.type === 'start') {
      const fonts = data.fonts.map((font, index) =>
          font instanceof Uint8Array ? font : {...font, load: () => ask({what: 'font', index})});
      shotium = await createShotium({wasm: data.wasm, systemFont: data.systemFont, fonts});
      port.postMessage({type: 'started'});
      return;
    }
    const {method, html, options} = data;
    if (data.fetch) {
      options.fetch = async (url) => {
        const {status, contentType, body} = await ask({what: 'fetch', url});
        return {
          ok: status >= 200 && status < 300,
          status,
          headers: new Headers({'content-type': contentType}),
          arrayBuffer: async () => body,
        };
      };
    }
    const result = await shotium[method](html, options);
    const images = result.tiles ? result.tiles.map((tile) => tile.image.buffer) : [result.image.buffer];
    port.postMessage({type: 'done', result, memory: shotium.memory}, images);
  } catch (error) {
    port.postMessage({
      type: 'failed', message: String(error?.message ?? error),
      stopped: error?.cause instanceof WebAssembly.RuntimeError,
    });
  }
}

if (port === globalThis) globalThis.addEventListener('message', (event) => handle(event.data));
else port.on('message', handle);
