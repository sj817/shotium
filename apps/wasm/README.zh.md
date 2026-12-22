# shotium 的 WebAssembly 版

[English](README.md)

把 shotium 引擎编译成 WebAssembly：Blink 排版，Skia 绘制，跑在浏览器 Worker、Node，或者任何有 WebAssembly 但加载不了原生二进制的宿主里。它和原生包是同一个引擎。只要字体文件相同，它渲染出的像素就和 Linux 原生引擎一样：引擎自带的全部参照测试页，以及两篇四万多像素高的长文，逐像素比对完全一致。Windows 和 macOS 原生引擎用系统自己的字体光栅化，字形边缘会有差别。

模块只有一个线程，不需要 `SharedArrayBuffer`，页面不必做跨源隔离就能用。它需要 WebAssembly SIMD：Chrome 和 Edge 91、Firefox 89、Safari 16.4、Node 16.4 及以上版本。

```sh
npm install @pixel.js/shotium-wasm
```

所有平台共用这一个包。`@pixel.js/shotium-wasm/shotium.wasm` 是模块文件本身，供打包工具或需要预先编译的宿主使用：把它传给 `wasm`。

## 用法

```js
import {createShotium} from '@pixel.js/shotium-wasm';

const shotium = await createShotium({fonts: [{family: 'Inter', src: '/fonts/Inter.woff2'}]});

const {image} = await shotium.render('<h1>Hello</h1>', {viewport: {width: 600, height: 200}});
```

`createShotium()` 启动引擎，模块编译完成后大约需要 50 ms。每个实例里 Blink 只能启动一次，所以拿到结果后请一直复用：第一张图要付冷缓存的代价，之后的会快好几倍。

### 放进 Worker，或者开多个

渲染会占住所在线程直到完成。引擎池把引擎放进 Worker 里，浏览器和 Node 都能用：页面不会卡住，还能同时渲染 `size` 个文档。

```js
const pool = await createPool({size: 2, fonts: await fontsFromCSS('/fonts.css')});
const {image} = await pool.render(html, {viewport: {width: 600, height: 200}});
await pool.close();
```

某个引擎出了致命错误，只有它正在做的那次渲染失败，引擎池会换一个新的。内存超过 `maxMemory`（默认 1 GiB）的引擎也会被换掉，因为 WebAssembly 的内存只有销毁实例才会归还。每个引擎各自保存一份用到的字体。

在浏览器里，`fetch` 要对方站点允许（CORS）才能跨域读取。对方不允许时，请给 `render()` 传一个走你自己服务器的 `fetch`。

### 实例里没有的东西

| | 原生引擎 | 这个模块 |
|---|---|---|
| 字体 | 系统字体 | 由你声明，文档用到时才加载 |
| 子资源 | 走网络获取 | 用 `addResource()` 提供，或者交给 `render()` 去取 |
| 线程 | 光栅和编码有线程池 | 一个 |
| HEIC/HEIF 图片 | 通过系统里的 libheif 解码 | 不解码：libheif 是 LGPL 许可，而且 Chrome 本身也不显示 HEIC |

**字体。** 只需说明有哪些字体，`render()` 会自己加载文档用到的那些。

```js
import {createShotium, fontsFromCSS, localFonts, systemFonts} from '@pixel.js/shotium-wasm';

await createShotium({fonts: await systemFonts()});               // Node：本机已安装的字体
await createShotium({fonts: await localFonts()});                // Chromium，需用户点击：同上
await createShotium({fonts: await fontsFromCSS('/fonts.css')});  // 任何 @font-face 样式表
await createShotium({fonts: [
  {family: 'Inter', src: '/fonts/Inter.woff2', weight: '100 900'},
  {family: 'Noto Sans SC', src: '/fonts/sc-1.woff2', unicodeRange: 'U+4E00-9FFF'},
]});
```

- `systemFonts()` 只读每个文件的名称和字符表，不读字形：在一台台式机上，392 个文件用了 0.3 秒、8 MB，之后渲染一行五种文字只加载了其中 7 个。可以传 `directories`，也可以用 `files` 自己指定文件和顺序。
- 网页字体在文档点名时加载；别的字体都没有的字符，只要落在它的 `unicodeRange` 里，也会加载它。文档自己写了同名 `@font-face` 时，以文档的为准。Google Fonts 和 Fontsource 的样式表可以直接交给 `fontsFromCSS()`。
- 出来的图和一次加载全部已声明字体时相同，与之前渲染过什么无关。
- `addFont()` 可以随时再添加以上任何一种，也接受字体文件的字节：TrueType、OpenType、WOFF、WOFF2。同步的 `screenshot()` 不加载任何东西，要用它就得直接给字节。
- 加载失败的字体会列在 `missingFonts` 里。

字体族可以用它字体文件里的任何一个名字找到，本地化的名字也算（`微软雅黑` 和 `Microsoft YaHei` 都行）；可变字体的每个命名实例都单独算一个字面，和桌面系统列出它们的方式一样。通用字体族的含义和 Chrome 相同：`serif` 是 Times New Roman，`sans-serif` 是 Arial，`monospace` 是 Courier New；这些字体没有添加时，由第一个添加的字体顶替。`system-ui` 指向 `systemFont` 给的字体族，不给就不匹配任何字体。文档的字体里都没有的字符，按 Linux 的方式去找：先找最适合文字 `lang` 的字体，再在所有字体里找，fontconfig 优先的排在前面。没有 Arial、Times New Roman 或 Courier New 时，由对应的 Liberation 字体顶替，这也和 Linux 一样。实例里至少要有一个字体，一个都没有就截图会直接报错。

**子资源。** 对 WebAssembly 的同步调用没法等宿主，所以渲染需要的东西要提前给。`screenshot()` 用已经提供的资源渲染，并返回文档请求了但没找到的 URL。`render()` 替你做完这件事：它先只排版、不绘制，看文档请求了哪些资源，用 `fetch` 取回来交给引擎；如此重复，直到不再有新的请求，最后只截一次图。取不回来的会留在 `missing` 里。

`data:` URL 不需要这些，它们直接就地解码。

**编码。** 以字符串传入的文档一律按 UTF-8 处理，不管标记里声明了什么。以字节传入时，按文件的方式解码：先看字节序标记，再看 `<meta charset>`，最后自动检测。

## 接口

```ts
createShotium(options?: {wasm?: Bytes | string | URL | WebAssembly.Module, fonts?: Font[], systemFont?: string}): Promise<Shotium>
createPool(options?: {...the same, size?: number, maxMemory?: number}): Promise<ShotiumPool>
```

- `wasm`：编译好的模块字节，或者它的 URL。默认从加载器旁边加载 `shotium.wasm`。
- `fonts`：第一次渲染前要添加的字体。
- `systemFont`：CSS `system-ui` 指向的字体族，例如 `'Segoe UI'`。不给时 `system-ui` 不匹配任何字体，和 Linux 引擎一样。

```ts
shotium.addFont(font | fonts): number
shotium.addResource(url, bytes, contentType?): void
shotium.clearResources(): void
shotium.screenshot(html, options?): {image: Uint8Array, missing: string[], missingFonts: string[], stats: CaptureStats}
shotium.render(html, options?): Promise<{image: Uint8Array, missing: string[], missingFonts: string[], stats: CaptureStats}>
shotium.screenshotTiles(html, options): {tiles: Tile[], missing: string[], missingFonts: string[], stats: CaptureStats}
shotium.renderTiles(html, options): Promise<{tiles: Tile[], missing: string[], missingFonts: string[], stats: CaptureStats}>
```

`stats` 和 Node 包的一样：请求数、字节数，以及各阶段的毫秒数。分块方法对应 Node 包的 `screenshotTiles()`：用 `options.tile.height` 把截图区域切成多块，每块最多 32,000 CSS 像素高，各自单独编码；`x`、`y`、`width`、`height` 是这一块在文档里的位置，单位是 CSS 像素。所有分块来自同一次加载和排版。

模块最多可以用到 4 GB 内存。如果它出了致命错误（内存耗尽，或者走到了少数几条没有实现的代码路径），这次调用会抛出异常，这个实例之后的所有调用也都会抛出异常；这时需要新建一个实例。

`options` 就是 Node 包的 [`ScreenshotOptions`](../typescript/README.zh.md)，名字和默认值都一样：`type`、`quality`、`scale`、`fullPage`、`selector`、`clip`、`omitBackground`、`viewport`、`pageGotoParams`。这里的 `file` 是文档的 URL，相对引用按它解析，引擎不会去获取它；默认是 `http://localhost/`。涉及文件系统或网络的选项（`path`、`cache`、`headers`、`allowFileAccess`）会被拒绝。`render()` 另外接受 `fetch`，用来替换全局的 `fetch`。

## 演示

```sh
node apps/wasm/demo/serve.mjs      # http://localhost:8787/demo/
```

页面在 Worker 里运行引擎。可以从文件添加字体；浏览器支持 Local Font Access API 的话，也可以直接用本机字体。然后点渲染。

## 体积

模块 25.6 MiB，gzip 后 10.2 MiB，Brotli 后 7.8 MiB。

## 速度

单线程，在一台 x64 台式机上用 Node 24 测：引擎启动约 120 ms；800×600 的卡片热渲染 16 ms；`shot/testdata` 里的两篇 bilibili 长文（1440 宽，高 41,490 和 46,384 像素，各有 50 到 64 张照片）热渲染分别 0.74 秒和 2.75 秒，第一次渲染连取资源一共 1.2 秒和 3.1 秒。长页面的大部分时间花在缩放照片、压缩 PNG 和解码 JPEG 上；原生引擎会把这些分给多个线程。

移植的做法，以及它对引擎做了哪些改动，见 [apps/docs/wasm.md](../docs/wasm.md)。

## 自行构建

在仓库检出目录里运行：

```sh
pnpm build:wasm            # 生成 apps/wasm/dist/shotium.mjs 和 shotium.wasm
pnpm verify:wasm           # 在 Node 下检查；加 --fonts 则与 Linux 原生引擎对比
pnpm verify:wasm-browser   # 在本机已安装的浏览器里检查
```
