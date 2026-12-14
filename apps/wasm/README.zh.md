# shotium 的 WebAssembly 版

[English](README.md)

把 shotium 引擎编译成 WebAssembly：Blink 排版，Skia 绘制，跑在浏览器 Worker、Node，或者任何有 WebAssembly 但加载不了原生二进制的宿主里。它和原生包是同一个引擎，图形、图片和网页字体渲染出来的像素一致。

模块只有一个线程，不需要 `SharedArrayBuffer`，页面不必做跨源隔离就能用。

这个目录还没有发布。先构建模块，再导入 `index.mjs`。

```sh
pnpm build:wasm        # 生成 apps/wasm/dist/shotium.mjs 和 shotium.wasm
pnpm verify:wasm       # 在 Node 下检查，并与 out/Shot 的原生引擎对比
```

## 用法

```js
import {createShotium} from './apps/wasm/index.mjs';

const shotium = await createShotium();
shotium.addFont(await (await fetch('/fonts/Inter.ttf')).arrayBuffer());

const {image} = await shotium.render('<h1>Hello</h1>', {viewport: {width: 600, height: 200}});
```

`createShotium()` 启动引擎，模块编译完成后大约需要 50 ms。每个实例里 Blink 只能启动一次，所以拿到结果后请一直复用：第一张图要付冷缓存的代价，之后的会快好几倍。

### 实例里没有的东西

| | 原生引擎 | 这个模块 |
|---|---|---|
| 字体 | 系统字体 | 只有 `addFont()` 给进来的 |
| 子资源 | 走网络获取 | 用 `addResource()` 提供，或者交给 `render()` 去取 |
| 线程 | 光栅和编码有线程池 | 一个 |

**字体。** 第一个添加的字体是默认字体：`sans-serif` 等通用字体族，以及没人添加过的字体族，都落到它上面。文档指定的字体里没有的字符，会按添加顺序到所有字体里去找。先加一个拉丁字体，再加一个中日韩字体，混排文字的回退方式就和桌面上一样。

**子资源。** 对 WebAssembly 的同步调用没法等宿主，所以渲染需要的东西要提前给。`screenshot()` 用已经提供的资源渲染，并返回文档请求了但没找到的 URL。`render()` 替你做完这件事：它用 `fetch` 取回这些 URL，提供给引擎，然后重新渲染，直到不再有新的请求。取不回来的会留在 `missing` 里。

`data:` URL 不需要这些，它们直接就地解码。

**编码。** 以字符串传入的文档一律按 UTF-8 处理，不管标记里声明了什么。以字节传入时，按文件的方式解码：先看字节序标记，再看 `<meta charset>`，最后自动检测。

## 接口

```ts
createShotium(options?: {wasm?: Bytes | string | URL, fonts?: Bytes[]}): Promise<Shotium>
```

- `wasm`：编译好的模块字节，或者它的 URL。默认从加载器旁边加载 `shotium.wasm`。
- `fonts`：第一次渲染前要添加的字体。

```ts
shotium.addFont(bytes): number
shotium.addResource(url, bytes, contentType?): void
shotium.clearResources(): void
shotium.screenshot(html, options?): {image: Uint8Array, missing: string[]}
shotium.render(html, options?): Promise<{image: Uint8Array, missing: string[]}>
```

`options` 就是 Node 包的 [`ScreenshotOptions`](../typescript/README.zh.md)，名字和默认值都一样：`type`、`quality`、`scale`、`fullPage`、`selector`、`clip`、`omitBackground`、`viewport`、`pageGotoParams`。这里的 `file` 是文档的 URL，相对引用按它解析，引擎不会去获取它；默认是 `http://localhost/`。涉及文件系统或网络的选项（`path`、`cache`、`headers`、`allowFileAccess`）会被拒绝。`render()` 另外接受 `fetch`，用来替换全局的 `fetch`。

## 演示

```sh
node apps/wasm/demo/serve.mjs      # http://localhost:8787/demo/
```

页面在 Worker 里运行引擎。可以从文件添加字体；浏览器支持 Local Font Access API 的话，也可以直接用本机字体。然后点渲染。

## 体积

模块 32.4 MiB，gzip 后 10.9 MiB，Brotli 后 8.9 MiB。还没有做过体积优化：链接时没有用 `wasm-opt`，也没有开 LTO。

移植的做法，以及它对引擎做了哪些改动，见 [apps/docs/wasm.md](../docs/wasm.md)。
