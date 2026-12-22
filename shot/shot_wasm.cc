// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The WebAssembly entry points.
//
// The module is a library for its host, a Worker or Node, and has one thread:
// the one the host calls it on. Every call runs to completion before it
// returns. Nothing here waits for the host, because a synchronous call into
// WebAssembly cannot be answered until it has returned; what a document needs
// from outside is given to the engine before the call that renders it.

#include <emscripten/emscripten.h>

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/no_destructor.h"
#include "base/run_loop.h"
#include "shot/shot_bytes.h"
#include "shot/shot_capture.h"
#include "shot/shot_capture_context.h"
#include "shot/shot_network.h"
#include "shot/shot_request.h"
#include "shot/shot_runtime.h"
#include "shot/shot_wasm_fonts.h"
#include "shot/shot_wasm_resources.h"
#include "third_party/blink/renderer/platform/fonts/font_cache.h"
#include "third_party/blink/renderer/platform/heap/thread_state.h"
#include "third_party/blink/renderer/platform/wtf/text/atomic_string.h"
#include "ui/gfx/geometry/rect.h"
#include "url/gurl.h"

namespace {

struct Engine {
  // Unwinds the singletons base builds. The module lives as long as its
  // instance, so this is never destroyed either.
  base::AtExitManager at_exit;
  std::unique_ptr<shot::ShotRuntime> runtime;
  shot::Bytes image;
  // A tiles capture's images, in document order; `image` stays empty.
  std::vector<shot::DeliveredTile> tiles;
  std::string error;
  // The last capture's statistics, as JSON: StatsToValue(), which the
  // resident worker and the C ABI also send.
  std::string stats = "{}";
};

Engine& GetEngine() {
  static base::NoDestructor<Engine> engine;
  return *engine;
}

// Collects Blink's heap between captures.
//
// A collection cannot see what a WebAssembly frame holds in a local, so the
// renderer does none of its own here; see ShotRenderer::CollectDetachedPages.
// This is the one place that can: called from an entry point with the capture
// returned, when the only frames above are this file's, and they hold nothing
// from that heap. Tasks a capture left behind run first, so that the page it
// asked to have torn down is garbage by the time the heap is walked.
void CollectAtRest() {
  base::RunLoop().RunUntilIdle();
  blink::ThreadState::Current()->heap().ForceGarbageCollectionSlow(
      "shot", "between captures", cppgc::Heap::StackState::kNoHeapPointers);
}

// shotium_capture() and shotium_probe(): one request, to an image or to
// the end of layout.
int RunCapture(const char* request,
               size_t request_size,
               const char* document,
               size_t document_size,
               bool probe) {
  Engine& engine = GetEngine();
  engine.image = shot::Bytes();
  engine.tiles.clear();
  engine.error.clear();
  engine.stats = "{}";
  shot::ClearMissingHostResources();
  shot::ClearWantedHostFonts();
  if (!engine.runtime) {
    engine.error = "the engine has not been started";
    return -1;
  }
  // A native engine always has the system's fonts. Here a document with any
  // text and no font to draw it would reach Blink's FontCache::
  // CrashWithFontInfo() and abort the instance; say what is missing instead.
  if (!shot::HasHostFonts()) {
    if (probe && !shot::WantedHostFonts().empty()) {
      // One is declared; its bytes are the first thing the host has to bring.
      return 0;
    }
    engine.error =
        "this instance has no fonts: add at least one with addFont() first";
    return -1;
  }
  auto parsed =
      shot::ParseScreenshotRequest(std::string_view(request, request_size));
  if (!parsed.has_value()) {
    engine.error = parsed.error();
    return -1;
  }
  shot::CaptureStats stats;
  parsed->probe = probe;
  if (probe) {
    // How the region is sliced does not matter to a capture that stops
    // before painting, and Capture() refuses a tiles request.
    parsed->tile.reset();
  }
  std::string error;
  if (parsed->tile.has_value() && !probe) {
    auto tiles = shot::CaptureTiles(*engine.runtime, *parsed, &stats,
                                    std::string(document, document_size));
    if (tiles.has_value()) {
      engine.tiles = std::move(tiles).value();
    } else {
      error = tiles.error();
    }
  } else {
    auto captured = shot::Capture(*engine.runtime, *parsed, &stats,
                                  std::string(document, document_size));
    if (captured.has_value()) {
      engine.image = std::move(captured->image);
    } else {
      error = captured.error();
    }
  }
  base::JSONWriter::Write(shot::StatsToValue(stats), &engine.stats);
  CollectAtRest();
  if (!error.empty()) {
    engine.error = std::move(error);
    return -1;
  }
  return 0;
}

}  // namespace

extern "C" {

// Brings the engine up. Returns 0, or -1 with shotium_error() saying why.
// Blink can be started once per instance; a second call is a no-op.
EMSCRIPTEN_KEEPALIVE int shotium_start() {
  Engine& engine = GetEngine();
  if (engine.runtime) {
    return 0;
  }
  if (!base::CommandLine::InitializedForCurrentProcess()) {
    base::CommandLine::Init(0, nullptr);
  }
  logging::LoggingSettings log_settings;
  log_settings.logging_dest = logging::LOG_TO_STDERR;
  logging::InitLogging(log_settings);
  logging::SetMinLogLevel(logging::LOGGING_WARNING);

  auto runtime = shot::ShotRuntime::Create(shot::NetworkConfig());
  if (!runtime.has_value()) {
    engine.error = runtime.error();
    return -1;
  }
  engine.runtime = std::move(runtime).value();
  return 0;
}

// Adds a font file or collection to the ones documents are drawn with, and
// returns how many faces it held; zero if the bytes are not a font. The
// instance has no fonts but these. The first one added is what a generic
// family, or a family nobody added, falls back to. The bytes are copied.
EMSCRIPTEN_KEEPALIVE int shotium_add_font(const uint8_t* data, size_t size) {
  // SAFETY: the host passes `size` readable bytes at `data`.
  return shot::AddHostFont(UNSAFE_BUFFERS(base::span(data, size)));
}

// Declares fonts the host can load when a document uses them; shot_wasm_fonts.h
// says how. `slot` is the host's number for the file.
EMSCRIPTEN_KEEPALIVE int shotium_declare_font(int slot,
                                              int index,
                                              const uint8_t* outline,
                                              size_t size) {
  // SAFETY: the host passes `size` readable bytes at `outline`.
  return shot::DeclareHostFont(slot, index,
                               UNSAFE_BUFFERS(base::span(outline, size)));
}

EMSCRIPTEN_KEEPALIVE void shotium_declare_web_font(int slot,
                                                   int family,
                                                   int min_weight,
                                                   int max_weight,
                                                   int italic,
                                                   const uint32_t* ranges,
                                                   size_t count) {
  // SAFETY: the host passes `count` readable values at `ranges`.
  shot::DeclareHostWebFont(slot, family, min_weight, max_weight, italic != 0,
                           UNSAFE_BUFFERS(base::span(ranges, count)));
}

// The declared fonts the last capture used and that are not loaded, by slot.
EMSCRIPTEN_KEEPALIVE size_t shotium_wanted_font_count() {
  return shot::WantedHostFonts().size();
}

EMSCRIPTEN_KEEPALIVE int shotium_wanted_font(size_t index) {
  return shot::WantedHostFonts().at(index);
}

// Supplies a declared font. Returns 0 if the bytes are not that font.
EMSCRIPTEN_KEEPALIVE int shotium_load_font(int slot,
                                           const uint8_t* data,
                                           size_t size) {
  // SAFETY: the host passes `size` readable bytes at `data`.
  return shot::LoadHostFont(slot, UNSAFE_BUFFERS(base::span(data, size)));
}

EMSCRIPTEN_KEEPALIVE void shotium_drop_font(int slot) {
  shot::DropHostFont(slot);
}

// A stylesheet every document has besides its own, below them in the cascade:
// the @font-face rules of the fonts the host declared.
EMSCRIPTEN_KEEPALIVE void shotium_set_user_style(const char* css, size_t size) {
  shot::SetHostUserStyle(std::string_view(css, size));
}

// Names the family CSS `system-ui` means: what a desktop's interface font is
// to a native engine -- Segoe UI on Windows. Unnamed, `system-ui` matches
// nothing and the rest of the declared stack decides. Call it before the
// first capture; a family already resolved stays cached.
EMSCRIPTEN_KEEPALIVE void shotium_set_system_font(const char* family,
                                                  size_t size) {
  blink::FontCache::SetSystemFontFamily(blink::AtomicString::FromUtf8(
      std::string_view(family, size)));
}

// Supplies the bytes of something documents reference, under the URL they
// name it by: an image, a stylesheet, a web font. `content_type` is the
// Content-Type it would have been served with; empty means guess from the
// URL. The bytes are copied and stay until shotium_clear_resources().
EMSCRIPTEN_KEEPALIVE void shotium_add_resource(const char* url,
                                               size_t url_size,
                                               const char* content_type,
                                               size_t content_type_size,
                                               const uint8_t* data,
                                               size_t size) {
  // SAFETY: the host passes `size` readable bytes at `data`.
  shot::AddHostResource(GURL(std::string_view(url, url_size)),
                        std::string_view(content_type, content_type_size),
                        UNSAFE_BUFFERS(base::span(data, size)));
}

EMSCRIPTEN_KEEPALIVE void shotium_clear_resources() {
  shot::ClearHostResources();
}

// The URLs the last capture asked for and had not been given, for a host
// that wants to supply them and capture again. An instance has no network.
EMSCRIPTEN_KEEPALIVE size_t shotium_missing_count() {
  return shot::MissingHostResources().size();
}

EMSCRIPTEN_KEEPALIVE const char* shotium_missing_url(size_t index) {
  const auto& missing = shot::MissingHostResources();
  return index < missing.size() ? missing[index].c_str() : "";
}

// Renders one document.
//
// `request` is the JSON object every entry point takes; shot_request.h has
// the fields. Its `file` is the document's URL, the one its relative
// references resolve against, and `document` is the markup itself: nothing is
// fetched for it.
//
// Returns 0 with the encoded image in shotium_image_data() and
// shotium_image_size(), or -1 with shotium_error() saying why. The image is
// the engine's until the next call.
EMSCRIPTEN_KEEPALIVE int shotium_capture(const char* request,
                                         size_t request_size,
                                         const char* document,
                                         size_t document_size) {
  return RunCapture(request, request_size, document, document_size,
                    /*probe=*/false);
}

// shotium_capture() up to layout and no further: what the document asks for
// is recorded for shotium_missing_url(), and no image is made. A host that
// will supply what is missing and capture again saves the raster and encode
// of a capture it would throw away.
EMSCRIPTEN_KEEPALIVE int shotium_probe(const char* request,
                                       size_t request_size,
                                       const char* document,
                                       size_t document_size) {
  return RunCapture(request, request_size, document, document_size,
                    /*probe=*/true);
}

// A request with `tile` set is captured as tiles: shotium_tile_count() of
// them, each with its region in CSS pixels of the document and its own
// encoded image, valid until the next call.
EMSCRIPTEN_KEEPALIVE size_t shotium_tile_count() {
  return GetEngine().tiles.size();
}

// x, y, width and height of tile `index`, into `out`.
EMSCRIPTEN_KEEPALIVE void shotium_tile_region(size_t index, int32_t* out) {
  const gfx::Rect& region = GetEngine().tiles.at(index).region;
  // SAFETY: the host passes four writable int32_t at `out`.
  auto values = UNSAFE_BUFFERS(base::span(out, 4u));
  values[0] = region.x();
  values[1] = region.y();
  values[2] = region.width();
  values[3] = region.height();
}

EMSCRIPTEN_KEEPALIVE const uint8_t* shotium_tile_data(size_t index) {
  return GetEngine().tiles.at(index).image.data();
}

EMSCRIPTEN_KEEPALIVE size_t shotium_tile_size(size_t index) {
  return GetEngine().tiles.at(index).image.size();
}

EMSCRIPTEN_KEEPALIVE const uint8_t* shotium_image_data() {
  return GetEngine().image.data();
}

EMSCRIPTEN_KEEPALIVE size_t shotium_image_size() {
  return GetEngine().image.size();
}

// The last capture's statistics as a JSON object, failed or not: the Node
// package's `stats`, the same names. Valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* shotium_stats() {
  return GetEngine().stats.c_str();
}

// The message of the last failure, valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* shotium_error() {
  return GetEngine().error.c_str();
}

}  // extern "C"
