# The WebAssembly engine

`shotium.wasm` is the whole engine, built by a second toolchain: Blink, Skia, ICU, the Rust codecs and font code, and `shot_core` unchanged except where this page says so. It is not a reduced renderer. The package a host uses is [apps/wasm](../wasm/README.md); this page is for changing the engine underneath it.

## Building

```sh
git clone https://github.com/emscripten-core/emsdk third_party/emsdk
third_party/emsdk/emsdk install 7.0.5
pnpm build:wasm --log out/ShotWasm/build.log
pnpm verify:wasm
```

`third_party/emsdk` is ignored by Git. `pnpm build:wasm` writes the SDK's configuration itself, so the SDK does not need to be activated in the shell. The SDK's clang has to accept Chromium's sources, so its version moves with the tree's own clang; 7.0.5 carries clang 24.

- The output directory is `out/ShotWasm`. Its default toolchain is still the host's, which builds the generators that run during the build. The engine is `//shot:shot_wasm` in `//build/toolchain/wasm:wasm`, reached through `//shot:wasm`, and exists only when `shot_enable_wasm` is set, so a native `gn gen` never evaluates it.
- Rust needs no second toolchain. The tree's `rustc` has the `wasm32-unknown-emscripten` target and GN builds the standard library from the bundled sources, as it does for every other target.
- A cold build is about 5,000 steps. `ninja` runs with `-k 0`, so one pass reports every failing step.
- `--diagnostics` links with function names and Emscripten's assertions. Use it to read an abort; the names alone are larger than the code.
- A successful build copies `shotium.mjs` and `shotium.wasm` to `apps/wasm/dist`.

On Windows, do not edit a widely included header while a build is running: a compiler has it mapped and the write fails.

## Platform

GN calls the platform `is_wasm`. C++ uses upstream's `BUILDFLAG(IS_ASMJS)`, which `build/build_config.h` already defines for `__wasm__` and already counts as POSIX. Most of `base` and `//net` compile as generic POSIX; a branch is added only where the generic code names something Emscripten's libc lacks.

The toolchain does not treat warnings as errors. The SDK's clang is a different build from the tree's and reports warnings that one does not have.

A source file that no capture reaches is left out rather than ported, and the module links with `-sERROR_ON_UNDEFINED_SYMBOLS=0`: a function with no implementation becomes a stub that aborts if called. What is unresolved today is descriptor watching (`MessagePumpEpoll`), ELF introspection, and fontconfig.

## One thread

The module is called on its host's thread and has no other. Each entry point runs to completion.

| Native | WebAssembly |
|---|---|
| `base::ThreadPool` workers | `ThreadPool::SetSingleThreadRunner()`: every pool task posts to the main thread's runner, in order |
| Raster strips on `RasterPool` threads | Rastered by the thread that consumes them (`shot_image_stream.cc`) |
| Image encoded in parallel blocks | One block |
| `cppgc::DefaultPlatform`, which starts a worker | `wasm_heap_platform.cc`: no worker, pages from the C heap |
| Network stack on the engine thread | Not started; see below |

Code that posts to the pool and then blocks until it finishes cannot work here: the task would run on the thread that is waiting. Emscripten's condition variables return at once, so such a wait spins forever rather than deadlocking. `node --inspect` or a worker-thread inspector session will show where.

## Collection

WebAssembly keeps locals and its operand stack outside linear memory, so a conservative scan of the stack cannot find a pointer held there. The heap is created with `StackSupport::kNoConservativeStackScan`, which stops allocation from starting a collection, and the renderer's two scanning collections are skipped. `shot_wasm.cc` collects with `kNoHeapPointers` after a capture has returned, when the only frames left are its own.

Do not add a collection anywhere a frame may hold a pointer into Blink's heap in a local.

## Memory

PartitionAlloc reserves aligned ranges with `mmap` and trims them, which Emscripten's `mmap` cannot do. `AllocPagesWithAlignOffset()` takes the block from the C heap at the alignment asked for instead. Page protection, decommit and discard do nothing, and `DecommittedMemoryIsAlwaysZeroed()` is false. cppgc's page allocator makes the same substitution.

Linear memory is never returned to the host, so discardable memory is plain heap memory. The module may grow to 4 GB (`-sMAXIMUM_MEMORY=4GB`), all wasm32 addresses; the package reads every pointer the module returns as unsigned for that reason. A trap -- out of memory, or an aborting stub -- leaves the instance unusable, and the package refuses every call after one.

## Fonts and subresources

An instance has no system fonts and no sockets. `shot_wasm_fonts.cc` is the font manager installed as `skia::DefaultFontMgr()`, holding the fonts the host adds. A family answers to every family name its fonts carry, localized ones included, and a variable font is entered once per named instance, as DirectWrite and fontconfig list them; otherwise a document asking for weight 400 of a variable font gets whatever instance the font defaults to. `shot_wasm_resources.cc` holds bytes the host supplied by URL, and `ShotURLLoader` answers `http` and `https` requests from it, failing and recording the ones not supplied.

Text is the native engines' text. Every platform but macOS, which uses CoreText, draws and measures with Fontations, with the settings `shot_runtime.cc` names: grayscale antialiasing, unhinted outlines at subpixel positions, contrast 1 and gamma 1.8 (Windows matches fonts with DirectWrite and hands them to Fontations; `shot_font_manager.cc`). Given the same font files, the module and a native engine render the same pixels. The parts that would differ are made not to:

- Fallback asks Windows' questions first, as Linux now does too (`fonts/script_table_fallback.cc`): the font without its bold or italic, then Windows' per-script families and its wide-coverage list from `fonts/win/font_fallback_win.cc`. Only then does each platform ask its own system: DirectWrite, fontconfig, or here the first font the host added that has the character.
- A capture with no font added is refused (`HasHostFonts()`): Blink treats a text run with no font at all as unreachable and would abort the instance.
- ICU's default locale is en-US on every platform, so a Han character with no language falls back by the same rule whatever the host's or the browser's language.
- `system-ui` is the family the host names with `systemFont`, or nothing. A native Windows engine reads it from the desktop: Segoe UI in English, Microsoft YaHei UI in Chinese.

The comparison that holds this is a native and a WebAssembly render of every page in `shot/testdata/demos`, both Bilibili articles and a text sample, with the module given the font files the Windows engine draws those pages with: all of them identical. `pnpm verify:wasm` runs it against the Windows engine; `--fonts <dir>` runs it anywhere else, with the native engine given a fontconfig that lists only that directory and `system-ui` left unset, as a Linux engine leaves it.

## CI

[wasm.yml](../../.github/workflows/wasm.yml) builds the module on Linux and runs that comparison against the Windows and Linux engines of the same tree, which `engine.yml` has found or built: `preview.yml` and `publish.yml` call it after that. The module has a fingerprint of its own, so a change to the native side alone reuses it and a change to it alone reuses the engines; one already compared with the same engines, package and scripts is not compared again. `pnpm package:wasm` then assembles `@pixel.js/shotium-wasm` at the main package's version, and `pnpm verify:wasm-package` installs the tarball in an empty project and renders with it. Windows uses the runner's fonts; Linux gets one directory -- the Microsoft core fonts for the families Chrome's generic ones name, Noto CJK and Noto Color Emoji -- shared by both sides. A cold build took 28 minutes on the runner's four cores. The build directory travels as `build-dir-wasm` and is saved whether or not ninja finished, so a run that stalls leaves the next one its objects. Both parity jobs also run `verify:wasm-browser`, which compares the images a pool makes in Chrome, Edge and Firefox with Node's, byte for byte. On a Linux host `build:wasm` adds `build/args/shot-wasm-linux-host.gn`: the generators are Linux programs there.

## Fonts on demand

A host declares fonts and loads the ones a layout uses (`shot/shot_wasm_fonts.h`, `apps/wasm/fonts.mjs`). The rule is that the image is the one an instance holding all of them would make.

- An installed font is declared by its *outline*: an sfnt with the tables that name the face and map its characters, and no glyphs. The font manager makes ordinary typefaces of these, so names, styles, fallback tables and coverage are answered by the code that answers for whole fonts. `FontCache::FontDataFromFontPlatformData()` reports each typeface text is set in, as opposed to one a search passed over; an outline there makes its file *wanted*. Loading swaps the typeface in place, so order never depends on when a file came.
- A web font is an `@font-face` rule in a user style sheet every document gets, so Blink's own matching and lazy loading apply, and its URL turns up among the missing resources under `https://fonts.shotium.invalid/`. It is also declared to the font manager, which consults it for characters nothing else has and as the default when no installed font is declared. A declared `unicode-range` holds there even where the file covers more.
- After any change `FontCache::Invalidate()` and `ResetFallbackFamilies()` drop what Blink concluded. The Windows fallback table otherwise remembers which families are absent.

`verify:wasm` renders every test page both ways, the second time in reverse order.

## Finding what a document needs

`render()` in the package does not capture to find out what a document references. `shotium_probe()` runs a capture with `ScreenshotRequest::probe` set, and `ShotRenderer::RenderDocument()` returns once the lifecycle is clean -- the region resolved and the viewport resized, as for the capture -- without painting, rastering or encoding. The package probes until nothing new is missing, then captures once; a capture that asks for more still goes round again. On the 46,384-pixel article that is one capture instead of two, 0.9 s less.

## SIMD

The toolchain compiles with `-msimd128 -msse2` and Rust with `+simd128`. Skia keys its vector code on `__SSE2__` alone, so it rasters through the SSE2 routines a native x64 engine has, which Emscripten lowers onto WebAssembly SIMD; the AVX2 routines are built to match them (`SK_RASTER_PIPELINE_MATCH_SSE2`). Without SIMD Skia falls back to a scalar pipeline with no 8-bit stages, which rounds differently and is several times slower.

Code that reads `__SSE2__` as "an x86 CPU" -- x86 vector typedefs, AVX2 behind a target attribute, SSE4.1 headers included for a runtime check -- is kept off that path under `__EMSCRIPTEN__`: skcms, and Blink's CSS fast paths, whose decimal parsing keeps the SSE2 branch's arithmetic so that a length parses to the same double. `shot_png.cc` filters rows with WebAssembly SIMD as it does with SSSE3 and NEON. `bindgen` is given the wasm32 target and the SDK's sysroot (`rust_bindgen_generator.gni`), since the cflags name neither and it would otherwise parse headers for the host.

emcc links at `-O2`, which runs binaryen over the module; that took it from 32.7 to 25.6 MiB.

Images are not parked in a scratch file: in WebAssembly that file is Emscripten's in-memory file system, so the bytes stay in the process, copied into a JS array that grows by copying, on the one thread.

`grit` builds resources for Linux in this toolchain, and Blink uses the Linux theme. Without that, `grit` evaluates `<if>` for the host it runs on.

## Entry points

`shot_wasm.cc` exports C functions the package in `apps/wasm` wraps: start, add a font, set the `system-ui` family, supply and clear resources, capture, probe, and read back the image or tiles, the missing URLs, the statistics (`StatsToValue()`, the Node package's `stats`) and the last error. A request with `tile` set is captured with `CaptureTiles()`. Results stay in the module until the next call.

## Files only this build reads

The tree is trimmed to the union of the native build graphs. A 32-bit or Emscripten build selects a few sources none of them do: zlib's portable `inflate.c`, PartitionAlloc's encoded freelist, BoringSSL's 32-bit field arithmetic, Abseil's Emscripten stack sources. They are listed in the whitelist of `scripts/tree/trim-tree.ts` until a workflow exports this graph. A build that stops on a missing include wants one more of these: take it from the revision in the directory's `README.shotium.md`, or from `git show 46768778b4ec^:<path>` for Chromium's own files.

## Not done

Threads, a network stack inside the module, and the disk cache. HEIF stays out: the native engines load the LGPL libheif as a shared library, which a single module cannot do the same way, and Chrome does not show HEIC either. macOS still draws text with CoreText and is not compared.
