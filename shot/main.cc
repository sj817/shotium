// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "base/at_exit.h"
#include "base/check_op.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/process/process.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "shot/shot_capture.h"
#include "shot/shot_options.h"
#include "shot/shot_profile.h"
#include "shot/shot_renderer.h"
#include "shot/shot_request.h"
#include "shot/shot_runtime.h"
#include "shot/shot_server.h"

#if BUILDFLAG(IS_POSIX)
#include <csignal>
#endif

namespace {

// shot turns markup into pixels, in this process, on this thread.
//
// It used to start with content::ContentMain: a browser main loop, a render
// process, a sandbox, an aura WindowTreeHost, a ui::Compositor and viz. All of
// that existed to be a *browser*; none of it is required to turn markup into
// pixels. core/svg/graphics/isolated_svg_document_host.cc has the same shape
// inside blink itself.
//
// There are two ways in. The command line renders one document and exits, which
// is what this was. --serve keeps the process alive and answers requests off
// stdin; blink is a process-wide singleton, so staying resident is the only way
// to render more than one document without paying to start a process each time.
// Both go through Capture(), so neither can drift from the other.
//
// Node uses a GN-built Node-API addon and the shared engine service, reaching
// the same Capture(). check-node.ts compares the images byte for byte.
// --serve is for a
// caller that wants a resident renderer and is not node.
// How a one-shot run ends once its image is written.
//
// Returning from main() tears the engine down: the frame is detached and the
// heap collected, the scheduler shut down, the thread pool joined, blink's
// and skia's statics destroyed, and a 43 MB image unmapped -- all of it for a
// process whose only reader has its file already. So the process ends here
// instead, with the output flushed, the way chrome's own renderers end: the
// kernel reclaims what a destructor would have.
//
// Except with a disk cache. The simple backend writes its index on shutdown
// and its entries from the thread pool, and an exit that gives neither the
// chance costs the next process an index rebuild -- so a run that was asked
// to cache takes the long way out.
int Exit(const shot::ShotOptions& options, int code) {
  if (!options.cache_dir.empty()) {
    return code;
  }
  fflush(stdout);
  fflush(stderr);
  base::Process::TerminateCurrentProcessImmediately(code);
}

int Main(int argc, const char** argv) {
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);

#if BUILDFLAG(IS_POSIX)
  // Ignore SIGPIPE, so that writing to a pipe nobody is reading returns EPIPE
  // rather than killing the process outright.
  //
  // Every write in this program checks its return value and has something to
  // do about a failure: --serve stops reading requests and exits with a code,
  // one-shot mode reports that it could not write the image. None of that runs
  // if the default disposition gets there first, which on POSIX it does -- so
  // on Linux and macOS the whole "stdout is gone" path was unreachable, and a
  // worker whose supervisor died mid-response reached the pool as killed by
  // signal 13 rather than as a process that noticed and stopped.
  //
  // //content does this in the same place and for the same stated reason
  // (content_main.cc, SetupSignalHandlers: "Always ignore SIGPIPE. We check
  // the return value of write."), which is where this process would have
  // inherited it from had it kept the browser. Windows needs no equivalent: a
  // broken pipe is an error out of WriteFile, which is what this code already
  // expects everywhere.
  CHECK_NE(SIG_ERR, signal(SIGPIPE, SIG_IGN));
#endif

  // Logging to stderr, explicitly. On Windows LOG_DEFAULT is
  // LOG_TO_SYSTEM_DEBUG_LOG -- OutputDebugString and nothing else -- so a
  // command-line tool that does not say otherwise throws away everything it
  // logs, including the page's own console errors. That is how a wrong
  // rendering stays silent.
  //
  // It also has to be stderr rather than stdout in --serve mode, where stdout
  // carries the framed protocol and one stray line would desynchronise it.
  //
  // WARNING and above by default so a normal run prints only what went wrong;
  // --verbose adds the per-request load log, which is the trace to read when a
  // subresource does not appear in the picture.
  logging::LoggingSettings log_settings;
  log_settings.logging_dest = logging::LOG_TO_STDERR;
  logging::InitLogging(log_settings);
  logging::SetMinLogLevel(
      base::CommandLine::ForCurrentProcess()->HasSwitch("verbose")
          ? logging::LOGGING_INFO
          : logging::LOGGING_WARNING);

  // argv is a pointer and a separate count -- the one place in the program
  // where that pairing is imposed from outside and cannot be expressed as a
  // container. UNSAFE_BUFFERS is the sanctioned way to say "the bounds are
  // known correct here"; argc is the C runtime's own count of argv.
  const auto argv_span =
      UNSAFE_BUFFERS(base::span(argv, static_cast<size_t>(argc)));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  auto parsed = shot::ParseShotOptions(args);
  if (!parsed.has_value()) {
    LOG(ERROR) << "shot: " << parsed.error() << "\n\n" << shot::GetUsage();
    return shot::kUsageExitCode;
  }
  if (parsed->show_help) {
    printf("%s\n", shot::GetUsage().c_str());
    return shot::kSuccessExitCode;
  }

  const bool serve = parsed->serve;
  // SHOT_PROFILE=1 with --verbose: the one-shot path's split between
  // bringing the engine up, the capture and the exit, after how long the
  // process took to reach main() at all -- the loader mapping a 43 MB
  // image, its static initialisers, the CRT.
  if (shot::ProfileEnabled()) {
    LOG(INFO) << "shot: profile process_to_main="
              << (base::Time::Now() - base::Process::Current().CreationTime())
                     .InMillisecondsF();
  }
  shot::ProfileStages stages("main");

  // Everything blink and //net need, brought up once. In --serve mode it stays
  // up for the life of the process and every request reuses it -- including the
  // HTTP cache, the connection pool and the cookie jar, which is most of what
  // makes a resident worker worth having.
  shot::NetworkConfig network_config;
  network_config.cache_dir = parsed->cache_dir;
  network_config.cache_max_bytes = parsed->cache_max_bytes;
  network_config.user_agent = parsed->user_agent;
  auto runtime = shot::ShotRuntime::Create(network_config);
  if (!runtime.has_value()) {
    LOG(ERROR) << "shot: " << runtime.error();
    return shot::kCaptureExitCode;
  }

  stages.Mark("runtime");

  if (serve) {
    return shot::RunServer(*runtime.value(), parsed->allow_file_access);
  }

  auto prepared = shot::PrepareShot(std::move(parsed).value());
  if (!prepared.has_value()) {
    LOG(ERROR) << "shot: " << prepared.error();
    return shot::kUsageExitCode;
  }
  // One document, then exit: nothing after the image is for anyone.
  (*runtime)->renderer().SetOneShot(true);

  shot::ScreenshotRequest request;
  request.file = prepared->target_url.spec();
  request.width = prepared->options.width;
  request.height = prepared->options.height;
  request.scale = prepared->options.scale;
  request.full_page = prepared->options.full_page;
  request.expand_viewport = prepared->options.expand_viewport;
  request.selector = prepared->options.selector;
  request.type = prepared->options.type;
  request.quality = prepared->options.quality;
  request.omit_background = prepared->options.omit_background;
  request.wait_until = prepared->options.wait_until;
  request.timeout_ms =
      static_cast<int>(prepared->options.timeout.InMilliseconds());
  // The command line was pointed at a local file and told to photograph it, so
  // it has already decided that the document may read the files it references.
  // A caller coming in over --serve has not, which is why this is a request
  // field and not a constant.
  request.allow_file_access = true;
  // --stdin: the bytes go with the request rather than through a file.

  if (prepared->options.tile_height > 0) {
    request.tile = shot::Tile{prepared->options.tile_height};
    // The engine writes the tiles itself, numbering them into the path.
    // page.png becomes page-{n}.png unless the caller placed {n} already.
    const base::FilePath& output = prepared->options.output_path;
    request.path = output.AsUTF8Unsafe().find("{n}") == std::string::npos
                       ? output.InsertBeforeExtensionASCII("-{n}")
                             .AsUTF8Unsafe()
                       : output.AsUTF8Unsafe();
    auto tiles = shot::CaptureTiles(**runtime, request, /*out_stats=*/nullptr,
                                    std::move(prepared->document));
    if (!tiles.has_value()) {
      LOG(ERROR) << "shot: " << tiles.error();
      return shot::kCaptureExitCode;
    }
    for (const shot::DeliveredTile& tile : *tiles) {
      printf("%s\n", tile.path.c_str());
    }
    stages.Mark("capture");
    stages.Finish();
    return Exit(prepared->options, shot::kSuccessExitCode);
  }

  // The engine writes the file itself, a row at a time as it encodes, so the
  // image never has to exist in this process as a whole. The write below is
  // the fallback for an engine that handed the bytes back instead.
  request.path = prepared->options.output_path.AsUTF8Unsafe();
  auto image = shot::Capture(**runtime, request, /*out_stats=*/nullptr,
                             std::move(prepared->document));
  stages.Mark("capture");
  if (!image.has_value()) {
    LOG(ERROR) << "shot: " << image.error();
    return shot::kCaptureExitCode;
  }
  stages.Finish();
  if (!image->wrote_path &&
      !base::WriteFile(prepared->options.output_path, image->image)) {
    LOG(ERROR) << "shot: could not write "
               << prepared->options.output_path.AsUTF8Unsafe();
    return shot::kCaptureExitCode;
  }
  return Exit(prepared->options, shot::kSuccessExitCode);
}

}  // namespace

#if BUILDFLAG(IS_WIN)
int wmain(int argc, const wchar_t** argv) {
  // Preserve the CRT's original argument order while converting UTF-16 paths.
  // CommandLine::argv() groups switches before positional values, which is
  // incompatible with ParseShotOptions' separate "--width 800" arguments.
  // SAFETY: argc is the CRT-provided element count for argv.
  const auto wide_args =
      UNSAFE_BUFFERS(base::span(argv, static_cast<size_t>(argc)));
  std::vector<std::string> utf8;
  for (const auto* argument : wide_args) {
    utf8.push_back(base::WideToUTF8(argument));
  }
  std::vector<const char*> pointers;
  for (const auto& argument : utf8) {
    pointers.push_back(argument.c_str());
  }
  return Main(argc, pointers.data());
}
#else
int main(int argc, const char** argv) {
  return Main(argc, argv);
}
#endif
