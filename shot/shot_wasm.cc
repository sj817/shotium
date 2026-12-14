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

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/no_destructor.h"
#include "base/run_loop.h"
#include "shot/shot_bytes.h"
#include "shot/shot_capture.h"
#include "shot/shot_network.h"
#include "shot/shot_request.h"
#include "shot/shot_runtime.h"
#include "third_party/blink/renderer/platform/heap/thread_state.h"

namespace {

struct Engine {
  // Unwinds the singletons base builds. The module lives as long as its
  // instance, so this is never destroyed either.
  base::AtExitManager at_exit;
  std::unique_ptr<shot::ShotRuntime> runtime;
  shot::Bytes image;
  std::string error;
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
  Engine& engine = GetEngine();
  engine.image = shot::Bytes();
  engine.error.clear();
  if (!engine.runtime) {
    engine.error = "the engine has not been started";
    return -1;
  }
  auto parsed =
      shot::ParseScreenshotRequest(std::string_view(request, request_size));
  if (!parsed.has_value()) {
    engine.error = parsed.error();
    return -1;
  }
  auto captured = shot::Capture(*engine.runtime, *parsed, nullptr,
                                std::string(document, document_size));
  CollectAtRest();
  if (!captured.has_value()) {
    engine.error = captured.error();
    return -1;
  }
  engine.image = std::move(captured->image);
  return 0;
}

EMSCRIPTEN_KEEPALIVE const uint8_t* shotium_image_data() {
  return GetEngine().image.data();
}

EMSCRIPTEN_KEEPALIVE size_t shotium_image_size() {
  return GetEngine().image.size();
}

// The message of the last failure, valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* shotium_error() {
  return GetEngine().error.c_str();
}

}  // extern "C"
