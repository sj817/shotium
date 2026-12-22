# Engineering reference

Read the section relevant to the task after [CLAUDE.md](../../CLAUDE.md).
This file holds engineering details that do not need to load for every task.
Commands and implementation facts should be checked against their linked source;
historical timings and build counts belong in the design records.

## Engine contracts

The main implementation path is:

```text
CLI / --serve / C ABI / Node addon
    -> Capture (shot_capture.cc), with EngineService for native API callers
    -> ShotRuntime and ShotRenderer
    -> Blink layout and paint record
    -> ImageStream strip rasterisation and encoding
    -> Bytes returned to the caller
```

- [shot_engine.h](../../shot/shot_engine.h) and
  [shot_engine.cc](../../shot/shot_engine.cc) own the native engine service.
  Blink initialises once per process; its work is serialised on the engine
  thread. Preserve the non-nestable queue so a nested resource-loading loop
  cannot start another capture inside the current one. The Node addon uses
  TSFN completion rather than occupying a libuv worker while Blink runs, and
  the TS package hands every capture to the engine immediately instead of
  queueing in JS.
- Raster is pipelined (`ShotRenderer::RenderPipelined`): a capture that is
  one image, one paint window and at most `ImageStream::IsSmall` hands its
  display list to the renderer's raster lane once painted, and the engine
  thread starts the next document -- but only when another capture is
  already queued (`SetOverlapProbe`, fed by `EngineThread::PostCapture`).
  With nothing behind it the hop only adds latency (1-3% on small captures
  awaited one at a time), so it rasters in place. One capture rasters at a
  time: the handover waits for the lane, and anything else that rasters or
  touches the retained surfaces and PNG blocks (`image_buffers_`), the `RasterPool` or the
  caches the raster reads (`PurgeMemory`, tiles, large captures) calls
  `DrainRaster()` first. So does every answer given on the engine thread --
  a failure before the paint, a tiles request -- or it overtakes the capture
  still on the lane; answers leave in request order
  (`pnpm verify:node-entry` checks it). The raster half (`RasterPrepared`)
  must not touch a Blink object or `CaptureContext::Current()`, which belongs
  to the capture being laid out on the engine thread; statistics travel in
  the job. `CaptureAndDeliverPipelined` merges the two halves and answers
  from whichever thread finishes last. Engine status is a snapshot taken
  before `ready_`, so `start()` does not wait behind the warm-up.
- [shot_runtime.cc](../../shot/shot_runtime.cc) owns process setup, fonts and
  feature flags. Keep `RasterInducingScroll` disabled: its paint operations
  require compositor scroll state that this engine does not provide.
- Text is one path on Windows, Linux and WebAssembly: Fontations typefaces
  (on Windows `shot_font_manager.cc` wraps the isolated DirectWrite
  manager, which only matches families and fallback), one
  `WebFontRenderStyle` and one contrast/gamma pair set in `shot_runtime.cc`
  (macOS draws with CoreText and keeps Skia's own pair),
  Blink's Fontations branches in `font_metrics.cc`, `simple_font_data.cc`
  and `font_cache_skia_win.cc`, and fallback that asks Windows' script table
  before the system on Linux and WebAssembly (`script_table_fallback.cc`). A platform branch there that is not about
  *finding* fonts makes the same page render differently per platform. This
  removes host ClearType/fontconfig/cache variation; it does not supply
  identical fonts to different machines. Compare determinism in a
  controlled environment and use explicit fonts in portable fixtures.
  On Windows the menu, small-caption and status fonts read their system
  metrics on first use. Preserve explicit host overrides and the fallback
  height rules. Long unicode-range lists may share parsed values within
  one CSS stream after a full match including the delimiter. Skip sorting
  and merging only for ascending ranges separated by a gap. Windows keeps
  up to 1024 glyph strikes under the existing byte limit. For plain
  horizontal Han text, a fragment completely outside a subset's ranges can
  move directly to the next face if the current face has no substitution
  tables. Preserve the fallback order, variation selectors and final attempt.
  Skia selects CPU routines at startup. Its vector raster pipeline must match
  the original rounding and reciprocal behaviour, including for blend modes;
  WebAssembly compiles the SSE2 routines onto wasm SIMD, so they must keep
  matching there too.
  Test colour gradients, transforms and transparent edges when changing it.
  Workers that need the same large mipmap share its construction. The
  lock covers the shared cache lookup and construction after lazy pixel
  generation. Preserve the distinction between Skia's round-down mip
  filter and the streaming PNG decoder's bilinear rounding.
- [shot_renderer.cc](../../shot/shot_renderer.cc) implements document setup,
  resource waiting and lifecycle updates. Blink's painted coordinates have a
  32767 CSS-pixel limit. Full-page and tile capture work around it with bounded
  viewport windows; changing the requested output size does not raise it.
  A fresh HTML frame receives the final URL during initialisation. The
  synchronous parser takes ownership of the main response and releases its
  bytes after decoding. Preserve BOM and charset detection, URL resolution
  and the separate initialisation path for SVG documents.
  Each capture owns a new frame, document and style resolver. Up to four
  weak entries can share parsed inline rules for identical text and parser
  context. Only blocks of at least 512 characters and at most 64 KiB qualify.
  Resource-bearing functions, escapes and at-rules other than `@media` and
  `@supports` bypass this cache. Evaluate media conditions in the new frame.
- Keep the renderer's GC policy intact when changing memory behaviour:
  collection is normally suppressed during capture, has a bounded fallback
  while waiting, and runs between captures when needed. After idle page
  teardown (or before the next page when requests queue), collect if the
  heap plus unreclaimed response bytes exceeds 4 MiB. The separate 16 MiB
  threshold controls early teardown before raster and allocator reclamation.
  The document owns its font set. Queue the ready notification with a weak
  reference so a detached document and its images can be collected before
  raster. `pnpm verify:net` exercises delayed font loading and fallback
  while `SHOT_WAIT_GC_MB` is low.
- [shot_image_stream.cc](../../shot/shot_image_stream.cc) handles strip
  rasterisation and encoding. PNG/JPEG and lossy WebP can stream row bands;
  lossless WebP needs the whole image. Preserve image/encoded-data lifetimes,
  tile coordinates and output ownership when changing the strip path.
  The decoder can take each block of a completed, uniquely owned image body.
  Move the owning vectors out of the segments, including the final partial
  block. Moving the const view silently copies the whole response. The
  parking writer pins the snapshot and writes those blocks in order. Only a
  complete write can replace the in-memory copy. Start parking while a request
  is outstanding or during the network-idle wait. A queued final load event
  alone should not pin the last image for a background write.
  Once parked, an image of at least 512 KiB can borrow a read-only view of
  the engine's own temporary file. If mapping fails, read back a copy. Keep
  the chunk reserved until the last reader has released its view. Reopening
  a resource URL here could return different pixels or bypass access checks.
  Static, non-interlaced PNGs eligible for mipmap reduction decode in batches
  of about 32 KiB. Skia must distinguish a single independent APNG frame
  from an animation. Compare odd dimensions and semitransparent sources.
  For YCbCr JPEGs with no embedded profile, Blink may require
  the original resolution to keep padded MCU edges out of the picture.
  Preserve that resolution through scanline decode and use the same Skia
  sampling coordinates as a full bitmap. Sequential JPEGs use Skia scanlines.
  Progressive JPEGs can deliver pairs of rows once every scan for those
  rows has finished. Discard the thumbnail on any decode failure and let
  Blink retry. Keep native JPEG reductions when available. Compare with
  `SHOT_STREAM_JPEG=0` and `SHOT_THUMBNAILS=0`.
  Static WebP frames without ICC profiles stream up to 32 decoded rows
  at a time through the same mip levels. For an exact half, consume row
  pairs inside the decoder callback and copy the unpaired tail before the
  decoder reuses its storage. Odd dimensions use Skia's original
  bilinear stage and quantized coordinates. Set `SHOT_STREAM_WEBP=0` and
  `SHOT_THUMBNAILS=0` together to compare against full-frame decode.
  Large captures can advance selected photo strips by up to 640 device rows
  (`SHOT_DECODE_AHEAD`). Their default worker limit is 12. The memory budget
  and explicit `SHOT_RASTER_THREADS` override still apply.
- [shot_capture.cc](../../shot/shot_capture.cc) accepts a local path, `file:`,
  `http:` or `https:` as the main document. Main-document `data:` URLs are
  unsupported; this does not describe the separate subresource-loading rules.
  Tests should write their HTML to a temporary file.
- Network work is split among `shot_url_loader.*`, `shot_network.*`,
  `shot_fetch.*` and `shot_cache.*`. Changes to fetching must preserve body
  budgets, redirect handling, cancellation and the file-access gate.
  `ShotNetwork` is built lazily: with no cache directory nothing in `//net`
  is created until the first http(s) request (`ShotNetwork::EnsureUp()`);
  with one, the context and cache are opened at start so `cacheActive` is
  answerable, and only the change notifier waits. Each asynchronous read
  holds its storage through completion or cancellation. File and HTTP reads
  use `Vector<char>::CreateForOverwrite`. Only completed read counts mark
  bytes as initialized. Shrink each block to that prefix before handing it
  off. Test a truncated response followed by a successful one. HTTP and local
  subresources transfer an owned `SegmentedBuffer` in `DidReceiveResponse`.
  A completed WebP may pin a contiguous block while libwebp borrows its
  bytes. The first 4 KiB of an unknown-length WebP can suggest a RIFF length
  for a reservation. Charge it to the existing fetch budget, keep reads at
  64 KiB or less and enforce the 64 MiB response limit on actual bytes.
  The hint never terminates a read. Keep fragmented input supported.
  The main document takes the response string. Keep callbacks, cancellation
  and accounting on the engine thread. The file queue overlaps at most one
  read with delivery of the previous response.
- [shot_image_stream.cc](../../shot/shot_image_stream.cc) writes PNG itself:
  each strip is compressed by the thread that rastered it (zlib level 1, Up
  filter, Sub on a strip's first row) and the runs are concatenated into one
  deflate stream. For large opaque strips, a poorly compressed prefix and
  a noisy tail together allow storing the remaining rows uncompressed.
  [shot_png.cc](../../shot/shot_png.cc) verifies repeating strips byte for
  byte, including alpha, before encoding one cycle of up to eight rows.
  Skia converts that cycle to straight RGBA for transparent output. Only
  opaque photographic strips use the Paeth compression probe. Keep strip
  starts independently decodable, preserve the Adler-32 of the filtered
  bytes and compare the entire decoded image on odd widths and partial strips.
  `SHOT_PNG_ADAPTIVE=0` keeps level 1 throughout.
  A nonzero `RowEncoder::BlockAlignment()` enables parallel
  `EncodeBlock()` calls with `AppendBlock()` in row order. PNG permits any
  row boundary. Lossy WebP requires even row starts for its shared chroma
  planes and uses sequential conversion across slice boundaries. JPEG uses
  equal intervals of whole 16-row MCU groups, with a possibly shorter final
  interval. The consumer emits one header and cycles through RST0 to RST7.
  Small or tiled images, incompatible intervals and `SHOT_JPEG_BLOCKS=0`
  use the sequential scan. The block borrows its pixmap only until
  `EncodeBlock()` returns.
  For single-pass method-2 WebP, the final encode can reuse the prediction
  modes computed during statistics collection. Check skips and coded
  macroblocks against the original bitstream.
  Lossless WebP may reuse the completed raster for its transforms. All
  readers must have finished before handing it to the encoder. At quality
  100 the fast matcher verifies the pixels of each proposed reference.
  Compare decoded pixels when checking changes to either compressed format.
  Background fills may skip margins only when no effect reads the backdrop.
  When a whole capture with a backdrop fits the 32 MiB strip budget, use
  one canvas and keep parallel encoding. On larger pages include the source
  effect, the transformed blur radius and, for non-axis-aligned filters,
  the projected height of the layer. Reuse the visible paint offsets for
  both the clear decision and playback. End the device at the bottom edge so clamped
  sampling cannot see the unused rows of a reused strip. Test both paths
  with `SHOT_SINGLE_STRIP=1` and `SHOT_STRIP_RASTER_PIXELS=0` separately.
  `SHOT_BAND_FILLS=0` disables the restricted fills.
  A raster filter graph can share intermediate images through its own Skia
  backend. Its cache dies with that evaluation, including all references to
  strip surfaces. Keep shared SVG filter branches in the regression set
  when changing this lifetime.
  Small resident captures can keep up to 64 PNG or JPEG strips totalling
  at most 512 KiB, or one complete WebP of at most 256 KiB. Reuse requires
  matching geometry, format, quality and alpha mode and a SHA-256 digest
  of the freshly rastered strip or all WebP input planes. Sampling can only
  reject candidates. The digest covers literal offsets, lengths and data.
  Every gap must match the previous row byte for byte. Set
  `SHOT_PNG_HISTORY`, `SHOT_JPEG_HISTORY` or `SHOT_WEBP_HISTORY` to zero
  to disable reuse for that format.
  On small resident captures, `SHOT_THUMBNAILS=0` disables reuse of
  downscaled PNG, JPEG and WebP images. Normally the first observation
  keeps metadata alone. Limit sources to 64 MiB. Hash the complete source
  when dimensions and length recur and the previous decode cost at least
  1 ms per MB. Hash immediately for a reduction of at least 8× per axis producing
  at most 256 KiB from an encoded source at most 1/32 of decoded N32 size.
  Keep at most 32 entries and 1 MiB of immutable pixels, prioritizing the
  decode time saved per byte. Count metadata-only entries against this same
  budget before deciding which sources to hash on the next capture. A large
  download still triggers page cleanup, but a small output can use this
  bounded history. Only a matching digest, image info, decode size and
  target size can reuse pixels. Do not skip loading or checking file access.
  Partial, animated and full-size images bypass this path. The first idle
  purge keeps at most 512 KiB of verified thumbnails taking at least 16 ms
  each to decode. The subsequent working-set trim and an explicit purge
  release all thumbnails.
- Disposing a `LocalFrameView` releases its current paint artifact's records.
  The captured cc display lists retain their own references and can still be
  rastered after page teardown. Do not leave these records alive until GC:
  their picture shaders can retain a new raster cache entry on every capture.
  The idle teardown drains dead-picture cache invalidations so the next
  capture's first raster does not inherit that cleanup work.
- Before exposing encoded bytes as a Node Buffer, `Bytes::TrimExcess()` may
  shrink heap-backed storage when the output is at most 1 MiB and unused
  capacity is at least 16 KiB and greater than one quarter of its size.
  The bounded copy avoids retaining the encoder's spare capacity for the
  lifetime of each returned Buffer. Larger and page-backed outputs stay in
  place; the Buffer finalizer still owns and frees the original `Bytes`.
- The engine keeps decoded web fonts between captures, keyed by the font's
  bytes (`FontCustomPlatformData::Create`, 24 MB, least recently used out
  first). A changed file misses the cache; only the decode is shared. The
  idle purge (`PurgeScope::kIdle`) keeps it and the Skia glyph cache;
  re-decoding sixty WOFF2 subsets was 68 ms of a 246 ms first capture after a
  pause. Only an explicit release (`kAll`) clears them.
- The resident entry points (`--serve`, `EngineService`) give a caller 16 ms
  to submit its first capture. Handling a request cancels the warm-up timer.
  A worker still waiting for input renders a small page (`WarmUp()` in
  `shot_capture.cc`) before starting its usual idle purge and trim timers.
  The one-shot CLI skips the sample page. Keep pipe requests and end of
  stream on the outer run loop in order, including during a nested page load.
- Native event loops count both microtasks and end-of-checkpoint callbacks
  until dequeued or destroyed. An empty count lets the main scheduler skip
  visiting agents for each isolated SVG. A nonzero count retains the normal
  traversal, pause rules and reentrancy guard.
- Encoder settings are chosen for time over bytes: JPEG uses the standard
  Huffman tables (`optimize_coding` off, 5-10% larger files for 35% less
  encode time) and lossy WebP uses libwebp method 2 (3-4% larger than method
  3 at the same PSNR, for a third of the encode time). Changing either
  changes output bytes, so paired-image checks must compare decoded pixels.

## API changes

Read [the C ABI header](../../shot/shot_api.h),
[the C ABI guide](../c-abi/README.md), and
[the TypeScript types](../typescript/src/types.ts) for the current contract.

- The ABI uses opaque handles, integers and UTF-8 JSON. Allocations stay with
  their owner: callers use `shot_buffer_free`, not their own allocator.
  Preserve output-clearing rules on errors and the once-per-process engine
  lifetime. Destroying a handle does not make Blink restartable.
- Keep ABI changes aligned with `shot_api.exports`, `shot_api.map` and
  `shot_abi_version()`. The ELF symbol map hides allocator symbols deliberately;
  exporting them can make host libraries free pointers through the wrong heap.
- A public screenshot option has matching fields in `types.ts`,
  `shot/shot_request.h`, the TS `toRequest()` validator and shared C++ readers.
  Review the native conversion in `apps/typescript/native/binding.cc` and
  the JSON adapters; do not introduce independent names or default values.
- Update `apps/typescript/README.md` and `README.zh.md` with public API changes,
  and the two `apps/c-abi/README*` guides when the C contract changes. The latter
  are shipped as `C_ABI.md` and `C_ABI.zh.md` in C ABI and language example archives.
- [binding.ts](../typescript/src/lib/binding.ts) tries the checkout's
  `out/Shot/shotium.node` before an installed platform package. A matching
  binding version does not prove that an old addon contains today's source.
  Rebuild the addon and identify the loaded binary before native tests or
  performance comparisons.
- Importing the package must not initialise Blink. Invalid options must reject
  before loading/starting the native engine. Rebuild `dist/` before tests that
  load the published entry point; generated declarations still need typechecking.
- [protocol.ts](../typescript/src/lib/protocol.ts) owns the worker/daemon wire
  format. Daemon wire generation, native binding version, C ABI version and npm
  version are separate compatibility mechanisms. Update the one affected and
  test negotiation rather than assuming a package-version bump handles it.
- Daemon endpoints depend on wire generation and configuration. Different
  configurations must not silently attach to the same incompatible daemon.

## Tooling conventions

Repository automation lives in `scripts/`, grouped as `build`, `verify`, `ci`,
`perf`, `package`, `tree` or `docs`. [The root package](../../package.json) maps
each command to one kebab-case `.ts` file; use that `pnpm` alias in documentation
and CI. Keep reusable code in `scripts/lib/` and tests next to the module.

| Need | Existing building block |
|---|---|
| Processes and retries | `execa`, `p-retry` |
| File discovery | `tinyglobby` |
| Argument parsing | `cac`, with the `pnpm` alias as the CLI name |
| Image decoding and comparisons | `sharp`, `pngjs`, `pixelmatch` |
| Paths, hashing, files | `node:path`, `node:crypto`, `node:fs/promises` |
| Output and tests | `picocolors`, `console.table`, `node:test` |

- Prefer these libraries over custom process wrappers, parsers, glob matchers
  or image decoders. New repository commands are TypeScript, not new `.py`,
  `.ps1` or `.cjs` utilities. Existing upstream build tools keep their own
  conventions; this rule is for shotium's repository tooling.
- Include a short purpose/rationale comment. Use a `cac` command action so
  unknown options are rejected rather than silently starting the default
  operation. Keep process exit handling at the command boundary.
- Resolve repository and user-supplied relative paths through
  [scripts/lib/repo.ts](../../scripts/lib/repo.ts). Root aliases launch another
  pnpm in `scripts/`, so `INIT_CWD` cannot reliably recover the user's original
  directory. State the repository-relative path rule in `--help`.
- Keep syntax compatible with `scripts/tsconfig.json` (`erasableSyntaxOnly`).
  `pnpm scripts:check` checks types and `pnpm scripts:test` runs the registered
  tests. Inspect `scripts/package.json` when adding a test in a new command
  group: its test globs are explicit.
- Install `scripts/` with its committed lockfile. `apps/typescript/` uses
  `pnpm install --no-lockfile` in CI because its optional platform packages may
  be pinned to an unpublished version; do not use `--no-optional` to hide that
  issue, since the package build also needs a native bundler dependency.
- There is no root pnpm workspace on purpose: a root `pnpm-workspace.yaml`
  makes `pnpm install` inside `apps/typescript/` or `apps/benchmark/` install
  the workspace instead of that project, and CI installs each standalone.
  Keep `scripts/`, `apps/typescript/` and `apps/benchmark/` as separate
  projects with their own lockfiles.

## Build and CI

The [build skill](../../.claude/skills/build-engine/SKILL.md) owns the local
build loop. Read the affected workflow and source action for CI changes.

- `build/args/shot.gn` holds shared defaults; Linux/macOS overlays carry
  platform-specific flags. Do not copy an overlay's flags into all platforms.
  Linux's `use_allocator_shim = false` avoids interposing the engine's allocator
  over host libraries.
- CHECK diagnostics can be a bare crash in the optimised configuration.
  Inspect the native stack when the normal build/error summary has no useful
  message; `CHECK(...) << message` is not a reliable logging channel here.
- Jumbo units group source files by directory before splitting them. A change
  in one platform's source list can expose anonymous-namespace, macro or include
  ordering collisions on that platform alone. Verify exclusions in freshly
  generated units on the owning target. Old generated units can remain on disk.
- Set `CHROMIUM_WIN_SDK_VERSION` and `win_ntddi_version` consistently. The
  Windows workflow computes them together; pinning only the SDK directory can
  silently disable declarations guarded by `NTDDI_VERSION`.
- ICU, Skia and Perfetto are tracked source slices; their `README.shotium.md`
  files describe the provenance. ICU data is generated from the tracked cast
  data. Static builds use the host Brotli tool to pack and round-trip large
  ICU tables while generating assembly. The runtime opens those tables on
  demand. Keep the generated input data in standard ICU format.
  Do not reintroduce a separate checkout or patch replay for these trees.
  The same holds for the eighteen former DEPS checkouts listed in
  `apps/docs/upstream-sync.md`: they keep only the files an engine build
  reads, and a build that needs another file takes it from upstream at the
  revision their `README.shotium.md` records.
- Preserve the `LASTCHANGE` pin and content-faithful mtimes when changing warm
  builds. Otherwise a source-identical checkout can rebuild many dependencies.
  Relevant code is in DEPS, `scripts/ci/stamp-mtimes.ts` and
  `scripts/build/icu-repack.ts`.
- Sharded builds merge outputs, Ninja logs and generated inputs. Read
  `scripts/build/shards.ts`, `scripts/lib/ninja-state.ts` and
  `scripts/ci/await-shards.ts` before changing that protocol. The final job also
  compiles a shard; assuming it only links changes the scheduling semantics.
- The engines are content-addressed. `pnpm ci:fingerprint`
  (`scripts/ci/fingerprint.ts`) hashes `git ls-tree -r HEAD` over every
  tracked file the native builds read -- unknown paths count; documentation,
  the TypeScript package, benchmarks, demos and the consuming workflows are
  excluded by explicit rules, and `PATHS_IGNORE` mirrors them as the
  `paths-ignore` of `engine.yml`. Every engine artifact is named after the
  fingerprint: `engine-<platform>-<fp>` (`shotium-cli-<platform>.7z`,
  `shotium-c-abi-<platform>.7z`, the version-free
  `shotium-node-<platform>.7z`, `provenance.json`),
  `ffi-evidence-<platform>-<fp>` (from `check-ffi.yml`, on success only),
  `build-dir-<platform>` (the ninja output directory, tar.zst) with a
  `build-dir-<platform>-<fp>` marker written only after a finished build
  and a `build-index-<platform>` cost table (`scripts/lib/build-index.ts`:
  source path -> milliseconds of the objects that read it, from the ninja
  logs) saved beside every directory. All keep for 90 days. `scripts/ci/engine-artifacts.ts` is the one lookup:
  it trusts an artifact only when the run that made it ran from this
  repository's code (or is the current run), pairs an engine only with
  evidence from the same run, and accepts only runs of the workflows that
  build engines.
- [engine.yml](../../.github/workflows/engine.yml) is the orchestrator: on
  push to `main`, on `workflow_dispatch` (`force`, `targets`) and as a
  reusable workflow from `preview.yml` and `publish.yml`. Its `resolve` job
  computes the fingerprint and calls `engine-<os>.yml` only for the
  architectures with no artifact yet; a tree that changed nothing the build
  reads costs one small job. `pnpm ci:dispatch-engines --force` is the
  manual rebuild for what the fingerprint cannot see (a runner image, a
  toolchain the image supplies). The `resolve` job summary names the run
  each platform's engine comes from.
- [wasm.yml](../../.github/workflows/wasm.yml) builds the WebAssembly
  engine with its own `build-dir-wasm` and compares it page by page with
  the Windows and Linux engines of the same tree (apps/docs/wasm.md).
  `preview.yml` and `publish.yml` call it after `engine.yml`; it cannot call
  that itself, which already uses all four levels of reusable workflows.
  The module has its own fingerprint (`pnpm ci:fingerprint --scope wasm`):
  files only it reads (`WASM_ONLY`) build no native engine, and the native
  delivery builds no module. It reuses `wasm-<fp>` and skips the comparison
  when evidence names the same module, engines, package and check scripts.
- `engine-<os>.yml` read every input as `inputs.*`; under `workflow_call`
  `github.event.inputs` is the caller's event and would skip every
  conditional step. The build directory is restored from the artifact
  `ci:select-shards` chose -- the one saved at this very fingerprint, which
  means one runner and nothing to compile, or else the cheapest: for every
  usable candidate it fetches that run's commit (trees only) and its build
  index, diffs the engine inputs with `git diff-tree`, and prices the
  change; the runner count is one per tenth of a cold build that the price
  is worth, capped at the platform default, so a one-file fix gets one
  runner and a hot header the full default. A change the index cannot price (GN, DEPS, generator
  inputs, an incomplete directory, a commit GitHub no longer serves) keeps
  the default count. The directory is saved again after ninja, finished or
  not, as long as gn generated it; a job cancelled before that saves
  nothing, `ci:select-shards` ignores blobs under 1 MB, and an artifact
  that does not unpack to a build directory is a cold start, not a
  failure. `ci:engine-artifacts prune` keeps the newest directory of the
  three most recently active branches plus `main`'s, with their indexes.
  When no build-directory artifact is selected, the job starts cold. There is no Actions-cache fallback for build
  directories; only the compiler toolchains use the Actions cache.
- [preview.yml](../../.github/workflows/preview.yml) is the pull-request
  entry point: `engine.yml`, then [contract.yml](../../.github/workflows/contract.yml),
  which runs the package suites (`verify:node`, `node-entry`,
  `bilibili --package`, `daemon`, `daemon-protocol`) against the linux-amd64
  engine. A package-only PR meets a real engine in minutes; `engine.yml`
  does not listen to `pull_request` itself. Its `preview` job then
  assembles the eight platform packages from the node archives
  (`pnpm package:platform --from-archive`) and the WebAssembly package
  (`pnpm package:wasm`) and publishes them with the
  main package to pkg.pr.new (the pkg.pr.new GitHub App must be
  installed on the repository), then installs the main package from its
  preview URL in a clean directory to render `apps/demo-card/card.html`
  as the smoke test. pkg.pr.new takes
  one publish per workflow run (the server deletes the run's key after the
  first) of at most ~99 MiB, and the packages are 140 MiB,
  so `scripts/ci/publish-preview.ts` cuts them into batches: batch 0 goes
  with the main package in the pull request's own publish, and each other
  batch is published by a `workflow_dispatch` run of `preview.yml` itself
  (its `publish-batch` job), fed by an artifact of the packed tarballs and
  reporting its URLs back as an artifact, which the `preview` job waits for
  and writes into the main package's `optionalDependencies` before its own
  publish. The PR comment naming all ten packages is the script's, kept
  as one comment per PR by a marker and rewritten on every push; every
  publish runs with `--comment=off`, since pkg.pr.new's comment would name
  one publish's packages. Nothing in a batch run is for hands. Pull
  requests from forks get the engine and the contract suite, not the
  preview.
- [refresh.yml](../../.github/workflows/refresh.yml) re-uploads, on the
  first of each month and on dispatch, the engine, evidence and
  build-directory artifacts of `main`'s current fingerprint so a quiet
  stretch never lets them expire. An expired engine costs one build of
  that platform at the next push or release, so this is a convenience;
  GitHub pauses schedules after 60 days without repository activity, and
  a dispatch does the same job. After a change to the fingerprint's rules,
  dispatch it with `carry=<old fingerprint>` to keep the engines built from
  the same sources instead of building all eight again.
- [checks.yml](../../.github/workflows/checks.yml) runs package/harness/tooling
  checks without an engine, including packaging tests and actual example
  compression/extraction, and the fingerprint/artifact tests on every
  change under `.github/`. It also runs `verify:daemon-protocol` and
  `verify:bilibili --fixtures-only`.
- `engine-*.yml` build native artifacts and run engine checks according to
  their conditions; `check-ffi.yml` validates native delivery, assembling
  the npm platform package from the node archive the way `publish.yml`
  does. Inspect the architecture, mode, `run_checks`, step outcomes and
  the fingerprint before calling a platform verified. A probe or skipped
  step is not a runtime pass.
- Read failures with `gh run view -R sj817/shotium <id> --log-failed`.
  Publishing is covered by the [release skill](../../.claude/skills/release/SKILL.md);
  `publish.yml` calls `engine.yml` itself and takes the engines by
  fingerprint, so a tag needs nothing dispatched first.

## Release artifacts

- Platforms use windows/linux/macos and amd64/arm64; Linux musl adds a `-musl` suffix. Stable names and archive
  roots are `shotium-cli-<platform>`, `shotium-c-abi-<platform>` and
  `shotium-example-<language>`, each compressed as real `.7z`.
- Resource packs are compiled into every binary; no archive ships `.pak`
  files. CLI contains its executable and license. C ABI contains the
  shared library, header, English/Chinese guides and license; Windows also includes the import library. Examples contain tracked
  source/dependency/lock files, the page, docs and `manifest.json`, without
  native binaries. That manifest retains version, commit and file hashes.
- The eight release targets bundle libheif, libde265 and `HEIF-NOTICES.txt`
  beside the CLI, C ABI library and Node addon. Use the files from the same
  target archive, including the matching libc on Linux. The Windows loader
  resolves DLLs beside the module, macOS uses `@loader_path` and Linux uses
  `$ORIGIN`. The native delivery checks render both the still image and the
  first frame of a sequence on the target platform.
  The Windows x64 SDK uses libde265's CPU dispatcher. With CMake 3.19 or
  newer, only the SSE implementation receives the SSE4.1 compiler flag.
  Older CMake versions use the scalar build. Windows builds optimise the
  libheif container parser for size independently of the decoder.
- SemVer prereleases publish all eleven npm packages to `next` and create a
  GitHub prerelease. Release benchmarks run for stable versions.
- `pnpm package:cli` and `pnpm package:c-abi` stage separate empty directories;
  `--check` validates the exact file set of an extracted delivery.
  `pnpm package:examples` compresses and extracts all five examples to check
  their manifests. `SHOTIUM_SEVENZIP` can select a local 7-Zip executable.
- Engine workflows upload `engine-<platform>-<fingerprint>`, each containing
  its CLI, C ABI and node archives plus `provenance.json`. Native checks and
  five-language checks must have passed on all eight platforms at that
  fingerprint: the evidence artifact from the same run is what makes an
  engine publishable.
- The publisher downloads those (`pnpm ci:engine-artifacts download-set`),
  assembles the eight npm platform packages from the node archives at the
  release version (`pnpm package:platform --from-archive`), then runs
  `pnpm package:checksums --collect dist/engine --dir dist/release` after
  generating examples. One `SHA256SUMS` covers exactly 21 archives: 8 CLI,
  8 C ABI and 5 examples (go/python/rust/csharp/java). Lines are sorted by
  filename with lowercase SHA256, two spaces, basename and LF. Missing,
  duplicate, unexpected or tampered files stop publication; recheck with
  `pnpm package:checksums --dir dist/release --check` before upload.
- Upload exactly 22 assets; GitHub adds two automatic source archives for
  24 items on the Release page. The checksum list excludes itself, npm
  tarballs and those source archives. No per-archive checksum files.
- User download URLs use `releases/latest/download/<fixed-name>`; guides show
  how to check just selected attachments from `SHA256SUMS`. Native examples
  use `native/shotium-c-abi-<platform>/`, a required ABI check and an optional
  `releases/download/<tag>/` base for a matching historical release.
- The split starts with the next normal release. Preserve existing v0.7.0
  assets and historical measurements. Do not infer new sizes from old bundles.
  Existing non-Linux and glibc package names remain stable; the two musl
  packages add a `-musl` suffix. All eight native packages share the main
  package version. Rehearse `publish.yml` with `dry_run=true` on the final
  commit before tagging; a packaging change does not itself authorize release.

## Tests and measurements

- A rendering feature normally gets `shot/testdata/demos/NAME.html` and
  `NAME-ref.html`. Express expected pixels through a path unaffected by the
  feature, such as positioned coloured blocks or equivalent text layout.
- If an exact reference is not possible, declare a justified WPT-style `fuzzy`
  tolerance or use a smoke fixture and report that weaker evidence explicitly.
  Smoke success does not establish pixel equivalence.
- Protocol, resource, cache, budget and lifecycle behaviour belongs in the
  relevant `scripts/verify/*.ts` suite. Keep fixtures offline; the Bilibili
  fixture-only check establishes completeness/locality, not rendering.
- `apps/test/render/baselines/` is gitignored. Generate baselines from a
  pre-change binary. Never accept the candidate's own images as evidence that
  it preserved behaviour; without a prior baseline, use reftests and say so.
- `pnpm accept --skip-build` compares the corpus to the existing Chrome oracle
  by region. Check the oracle's provenance when interpreting differences;
  omitting `--skip-build` starts a build.
- `apps/demo-card/card.html` is the source for the five language demo copies.
  Change that source and run `pnpm demo:sync`; `--check` verifies the copies.
  C ABI and packaging changes also need `verify:ffi`/`verify:delivery` as
  described in the verification skill.
- Use [performance.md](performance.md) and the performance skill for A/B work.
  Keep engine comparisons on local fixtures and control cache configuration.
  A remote URL includes network/cache costs that can dominate rendering.
- Report peak private memory separately from working set. The process sampler
  itself costs CPU; do not run builds or another benchmark beside a measurement.
  Use `pnpm size:report` for linked binary contribution, not object-file size.
- Competitor failures, noisy samples and harness/shotium failures have different
  meanings in `apps/benchmark`. Read its README and recorded engine list before
  comparing platforms or publishing a result.

## Sources of changing facts

| Fact | Check here |
|---|---|
| Public version and platform pins | `apps/typescript/package.json` |
| Commands, dependencies and install boundaries | Root and project `package.json` files; current workflow steps |
| Upstream baseline and replay decisions | [upstream-sync.md](upstream-sync.md) and its linked state files |
| Current benchmark evidence | [benchmarks/LATEST.md](benchmarks/LATEST.md) and the identified run directory |
| Build parallelism and sharding defaults | `scripts/build/engine.ts`, `scripts/ci/select-shards.ts`, workflow inputs |
| Runtime tuning variables | Actual read sites in `shot/`, especially `shot_renderer.cc`, `shot_fetch.cc`, `shot_image_stream.cc` |
| SDK paths and machine capacity | Current host inspection and gitignored `CLAUDE.local.md` |

Design records explain past decisions; source, manifests and measured artifacts
establish current behaviour. Keep unsupported historical numbers out of the
main agent instructions.
