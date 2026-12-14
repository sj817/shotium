// The demo's Worker: the engine lives here so a render never blocks the page.
import {createShotium} from '../index.mjs';

let shotium;

async function start() {
  const started = performance.now();
  shotium = await createShotium();
  postMessage({type: 'ready', ms: performance.now() - started});
}

addEventListener('message', async ({data}) => {
  try {
    if (data.type === 'font') {
      const faces = shotium.addFont(data.bytes);
      postMessage({type: 'font', name: data.name, faces});
    } else if (data.type === 'render') {
      const started = performance.now();
      const {image, missing} = await shotium.render(data.html, data.options);
      postMessage(
          {type: 'image', image, missing, ms: performance.now() - started, mime: `image/${data.options.type ?? 'png'}`},
          [image.buffer]);
    }
  } catch (error) {
    postMessage({type: 'error', message: String(error?.message ?? error)});
  }
});

start().catch((error) => postMessage({type: 'error', message: String(error?.message ?? error)}));
