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

Linear memory is never returned to the host, so discardable memory is plain heap memory.

## Fonts and subresources

An instance has no system fonts and no sockets. `shot_wasm_fonts.cc` is the font manager installed as `skia::DefaultFontMgr()`, holding the fonts the host adds; `font_cache_wasm.cc` asks it for a fallback. `shot_wasm_resources.cc` holds bytes the host supplied by URL, and `ShotURLLoader` answers `http` and `https` requests from it, failing and recording the ones not supplied.

Text is drawn with one setting everywhere: grayscale antialiasing, no hinting, subpixel positioning. A native engine uses its platform's, so text is not expected to match a native image pixel for pixel. Shapes, decoded images and fonts whose glyphs sit on the pixel grid do; `pnpm verify:wasm` holds them to it.

`grit` builds resources for Linux in this toolchain, and Blink uses the Linux theme. Without that, `grit` evaluates `<if>` for the host it runs on.

## Files only this build reads

The tree is trimmed to the union of the native build graphs. A 32-bit or Emscripten build selects a few sources none of them do: zlib's portable `inflate.c`, PartitionAlloc's encoded freelist, BoringSSL's 32-bit field arithmetic, Abseil's Emscripten stack sources. They are listed in the whitelist of `scripts/tree/trim-tree.ts` until a workflow exports this graph. A build that stops on a missing include wants one more of these: take it from the revision in the directory's `README.shotium.md`, or from `git show 46768778b4ec^:<path>` for Chromium's own files.

## Not done

Threads and SIMD, a size pass, a network stack inside the module, HEIF and AVIF, the disk cache, and a published package.
