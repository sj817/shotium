// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_capture.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "base/check.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/functional/function_ref.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/run_loop.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "net/base/filename_util.h"
#include "net/base/mime_util.h"
#include "net/base/net_errors.h"
#include "net/http/http_request_headers.h"
#include "shot/shot_capture_context.h"
#include "shot/shot_fetch.h"
#include "shot/shot_network.h"
#include "shot/shot_profile.h"
#include "shot/shot_renderer.h"
#include "shot/shot_runtime.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace shot {
namespace {

// `file` is whatever the caller put in the request: a URL, or a path they
// expect to be treated as one. Resolving it here rather than in the JS layer
// keeps the two callers agreeing about what a bare path means.
base::expected<GURL, std::string> ResolveTarget(const std::string& file) {
  GURL url(file);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }

  base::FilePath path = base::FilePath::FromUTF8Unsafe(file);
  if (!path.IsAbsolute()) {
    base::FilePath current;
    if (base::GetCurrentDirectory(&current)) {
      path = current.Append(path);
    }
  }
  GURL from_path = net::FilePathToFileURL(path);
  if (!from_path.is_valid()) {
    return base::unexpected(base::StrCat({"cannot resolve ", file}));
  }
  return from_path;
}

bool IsNetworkScheme(const GURL& url) {
  return url.SchemeIs(url::kHttpScheme) || url.SchemeIs(url::kHttpsScheme);
}

// Reads the top-level document off the disk.
base::expected<RenderInput, std::string> ReadLocalDocument(const GURL& url) {
  base::FilePath path;
  if (!net::FileURLToFilePath(url, &path)) {
    return base::unexpected(base::StrCat({url.spec(), " is not a local file"}));
  }
  RenderInput input;
  input.url = url;
  if (!base::ReadFileToString(path, &input.body)) {
    if (CaptureContext* context = CaptureContext::Current()) {
      context->RecordResource(/*from_cache=*/false, /*failed=*/true, 0);
    }
    return base::unexpected(
        base::StrCat({"could not read ", path.AsUTF8Unsafe()}));
  }
  // Counted like any other resource. This is the top-level document rather
  // than a subresource, and it is the only one that does not reach either of
  // the two paths that count for themselves -- ShotFetch for http(s),
  // ShotURLLoader for a file: subresource. Without this a local page reported
  // `requests: 0` while the identical page over http reported 1, which is a
  // difference in the accounting and not in what happened.
  if (CaptureContext* context = CaptureContext::Current()) {
    context->RecordResource(/*from_cache=*/false, /*failed=*/false,
                            static_cast<int64_t>(input.body.size()));
  }
  // From the extension, because there is no server to say. This is how an SVG
  // or an XHTML file gets the parser it needs instead of being fed to the HTML
  // one, and net's table is the same one the file: protocol handler uses.
  std::string mime_type;
  if (net::GetMimeTypeFromFile(path, &mime_type)) {
    input.mime_type = mime_type;
  }
  return input;
}

// Fetches the top-level document over the network, blocking until it arrives.
//
// Blocking is what the shape of the pipeline asks for: Capture() is called from
// a request loop that has nothing else to do until this screenshot is finished,
// and ForceSynchronousDocumentInstall needs the whole body anyway. The run loop
// is what lets //net make progress in the meantime.
//
// The caller's extra headers are not a parameter here: ShotFetch takes them
// off the CaptureContext, which is also how the subresources get them. Passing
// them down this path as well would be a second way to say the same thing,
// and the two would eventually disagree about the same-origin rule.
base::expected<RenderInput, std::string> FetchDocument(
    const GURL& url,
    base::TimeDelta timeout) {
  // The first http(s) request in the process is what brings the network
  // stack up; a file: capture never pays for it.
  auto context = ShotNetwork::EnsureUp();
  if (!context.has_value()) {
    return base::unexpected(context.error());
  }
  if (!*context) {
    return base::unexpected(
        "the network stack is not up, so only file: URLs can be rendered");
  }

  base::RunLoop run_loop(base::RunLoop::Type::kNestableTasksAllowed);
  FetchResult result;
  bool answered = false;

  ShotFetch fetch(ShotFetch::Target::kDocument);
  fetch.Start(
      url, net::HttpRequestHeaders(), url::Origin::Create(url),
      base::BindOnce(
          [](base::RunLoop* loop, FetchResult* out, bool* answered,
             FetchResult in) {
            *out = std::move(in);
            *answered = true;
            loop->Quit();
          },
          &run_loop, &result, &answered));

  // The deadline is enforced here rather than inside ShotFetch because it is
  // the caller's timeout: the same number also bounds how long the subresources
  // get, and one clock for the whole request is easier to reason about than
  // two. Quitting the loop drops `fetch`, which cancels the request.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, run_loop.QuitClosure(), timeout);
  run_loop.Run();

  if (!answered) {
    return base::unexpected(base::StrCat(
        {"fetching ", url.spec(), " timed out after ",
         base::NumberToString(timeout.InMilliseconds()), "ms"}));
  }
  if (result.net_error != net::OK) {
    return base::unexpected(
        base::StrCat({"could not fetch ", url.spec(), ": ",
                      net::ErrorToShortString(result.net_error)}));
  }

  RenderInput input;
  // The final URL, not the requested one: everything the document references
  // relatively resolves against where it actually came from.
  input.url = result.final_url;
  input.body = std::move(*result.document);
  // `result.charge` is dropped with `result` at the end of this function,
  // while the bytes go on to the renderer. Deliberate, and the one place the
  // budget stops following the bytes: this is the top-level document, one
  // body, fetched before any subresource exists to be bounded against, and it
  // is handed to blink immediately. Carrying the claim further would put the
  // fetcher's budget in the renderer's header for a single buffer.
  input.charset = result.charset;
  // A server that sends no Content-Type gets the same treatment a browser
  // gives it for a top-level load: parse it as HTML.
  input.mime_type = result.mime_type.empty() ? "text/html" : result.mime_type;
  input.http_status = result.http_status;

  // A 4xx or 5xx is still a document, and photographing the error page is the
  // truthful answer to "what does this URL look like". The status is logged so
  // that a blank picture has something to explain it.
  if (result.http_status >= 400) {
    LOG(WARNING) << "shot: " << url.spec() << " answered HTTP "
                 << result.http_status;
  }
  return input;
}

// Everything a capture does before and after rendering: the context, the
// headers, the fetch of the document, the statistics on the way out. `render`
// is the part that differs between one image and several, and it is handed
// the document and the context to time itself against.
base::expected<void, std::string> WithDocument(
    ShotRuntime& runtime,
    const ScreenshotRequest& request,
    CaptureStats* out_stats,
    std::optional<std::string> document,
    base::FunctionRef<base::expected<void, std::string>(RenderInput&,
                                                        CaptureContext&)>
        render) {
  const base::TimeTicks started = base::TimeTicks::Now();

  // Up before the target is even resolved, so that a request refused for its
  // scheme still reports the timings it did spend. It comes down when this
  // function returns, on every path including the failures.
  CaptureContext capture;
  capture.set_allow_file_access(request.allow_file_access);

  int load_flags = 0;
  // The string was checked at parse time, so a failure here would mean the two
  // tables disagree rather than that the caller sent something odd.
  CHECK(CacheModeToLoadFlags(request.cache, &load_flags))
      << "unmapped cache mode " << request.cache;
  capture.set_load_flags(load_flags);

  // Delivered on the way out whatever happened, because the interesting case
  // for statistics is often the failure: forty subresources fetched and the
  // one that mattered timed out.
  base::ScopedClosureRunner deliver_stats(base::BindOnce(
      [](CaptureContext* capture, CaptureStats* out, base::TimeTicks started) {
        if (!out) {
          return;
        }
        capture->stats().total = base::TimeTicks::Now() - started;
        *out = capture->stats();
      },
      base::Unretained(&capture), out_stats, started));

  auto url = ResolveTarget(request.file);
  if (!url.has_value()) {
    return base::unexpected(url.error());
  }

  if (!request.headers.empty()) {
    net::HttpRequestHeaders headers;
    for (const auto& [name, value] : request.headers) {
      headers.SetHeader(name, value);
    }
    capture.SetExtraHeaders(std::move(headers), url::Origin::Create(*url));
  }

  const base::TimeTicks fetch_started = base::TimeTicks::Now();
  base::expected<RenderInput, std::string> input =
      base::unexpected(std::string());
  if (document.has_value()) {
    // Delivered by the caller. Counted as the one resource it is, the way a
    // document read off the disk is, so that `requests` means the same thing
    // whichever way the bytes arrived.
    RenderInput delivered;
    delivered.url = *url;
    delivered.body = std::move(*document);
    capture.RecordResource(/*from_cache=*/false, /*failed=*/false,
                           static_cast<int64_t>(delivered.body.size()));
    input = std::move(delivered);
  } else if (url->SchemeIsFile()) {
    input = ReadLocalDocument(*url);
  } else if (IsNetworkScheme(*url)) {
    input = FetchDocument(*url, base::Milliseconds(request.timeout_ms));
  } else {
    return base::unexpected(base::StrCat(
        {url->scheme(),
         ": is not a scheme this renderer can load; use http, https, file, or "
         "a local path"}));
  }
  capture.stats().fetch = base::TimeTicks::Now() - fetch_started;
  if (!input.has_value()) {
    return base::unexpected(input.error());
  }
  capture.stats().final_url = input->url.spec();
  capture.stats().http_status = input->http_status;

  const base::TimeTicks render_started = base::TimeTicks::Now();
  auto rendered = render(*input, capture);
  // The renderer reported its own encode time into the same stats block on
  // its way out, so what is left over here is parse, subresources, style,
  // layout and paint -- which is what `render` is documented to be.
  capture.stats().render =
      (base::TimeTicks::Now() - render_started) - capture.stats().encode;
  return rendered;
}

}  // namespace

base::expected<CaptureResult, std::string> Capture(
    ShotRuntime& runtime,
    const ScreenshotRequest& request,
    CaptureStats* out_stats,
    std::optional<std::string> document) {
  CaptureResult result;
  auto captured = WithDocument(
      runtime, request, out_stats, std::move(document),
      [&](RenderInput& input,
          CaptureContext&) -> base::expected<void, std::string> {
        auto rendered = runtime.renderer().Render(input, request);
        if (!rendered.has_value()) {
          return base::unexpected(rendered.error());
        }
        result.image = std::move(rendered->bytes);
        result.size = rendered->size;
        result.wrote_path = !rendered->path.empty();
        return base::ok();
      });
  if (!captured.has_value()) {
    return base::unexpected(captured.error());
  }
  return result;
}

base::expected<std::vector<DeliveredTile>, std::string> CaptureTiles(
    ShotRuntime& runtime,
    const ScreenshotRequest& request,
    CaptureStats* out_stats,
    std::optional<std::string> document) {
  if (!request.tile.has_value()) {
    return base::unexpected("a tiles capture needs tile.height");
  }
  // Checked before anything is fetched: a path that would have every tile
  // overwrite the last is a mistake worth catching in the first millisecond.
  const bool to_path = !request.path.empty();
  if (to_path && request.path.find("{n}") == std::string::npos) {
    return base::unexpected(
        "path for a tiles capture must contain {n}, which becomes each "
        "tile's number: page-{n}.png writes page-1.png, page-2.png, ...");
  }

  std::vector<DeliveredTile> tiles;
  auto captured = WithDocument(
      runtime, request, out_stats, std::move(document),
      [&](RenderInput& input,
          CaptureContext&) -> base::expected<void, std::string> {
        return runtime.renderer().RenderTiles(
            input, request,
            base::BindRepeating(
                [](std::vector<DeliveredTile>* tiles, bool to_path,
                   const std::string& path_template,
                   EncodedTile tile) -> base::expected<void, std::string> {
                  DeliveredTile delivered;
                  delivered.region = tile.region;
                  delivered.size = tile.size;
                  if (!tile.path.empty()) {
                    // The engine streamed the tile into the file itself.
                    delivered.path = std::move(tile.path);
                    tiles->push_back(std::move(delivered));
                    return base::ok();
                  }
                  if (!to_path) {
                    delivered.image = std::move(tile.bytes);
                    tiles->push_back(std::move(delivered));
                    return base::ok();
                  }
                  std::string path = path_template;
                  base::ReplaceSubstringsAfterOffset(
                      &path, 0, "{n}",
                      base::NumberToString(tiles->size() + 1));
                  if (!base::WriteFile(base::FilePath::FromUTF8Unsafe(path),
                                       tile.bytes)) {
                    return base::unexpected("could not write " + path);
                  }
                  delivered.path = std::move(path);
                  tiles->push_back(std::move(delivered));
                  return base::ok();
                },
                &tiles, to_path, request.path));
      });
  if (!captured.has_value()) {
    return base::unexpected(captured.error());
  }
  return tiles;
}

base::expected<CaptureResult, std::string> CaptureAndDeliver(
    ShotRuntime& runtime,
    const ScreenshotRequest& request,
    CaptureStats* out_stats) {
  auto result = Capture(runtime, request, out_stats);
  if (!result.has_value()) {
    return base::unexpected(result.error());
  }
  if (request.path.empty() || result->wrote_path) {
    // Nothing named, or the engine streamed the image into the file itself.
    return result;
  }

  // The engine handed the bytes back after all: write them. FromUTF8Unsafe
  // rather than a validated conversion because the path came in as UTF-8 JSON
  // and there is nothing to validate it against; a path that is not a path
  // fails at the write, which is where the caller can be told about it by
  // name.
  const base::FilePath path = base::FilePath::FromUTF8Unsafe(request.path);
  if (!base::WriteFile(path, result->image)) {
    return base::unexpected("could not write " + request.path);
  }
  result->image = Bytes();
  result->wrote_path = true;
  return result;
}

namespace {

// Where the two halves of a pipelined capture meet: this thread's, which
// fetched, laid out and painted, and the raster's, which may finish on the
// lane before this thread has even unwound or long after. Whichever arrives
// second delivers, so the caller hears once, with everything.
class PipelinedCapture : public base::RefCountedThreadSafe<PipelinedCapture> {
 public:
  PipelinedCapture(std::string path, base::TimeTicks started, CaptureDone done)
      : path_(std::move(path)), started_(started), done_(std::move(done)) {}

  PipelinedCapture(const PipelinedCapture&) = delete;
  PipelinedCapture& operator=(const PipelinedCapture&) = delete;

  // This thread's half. `rendering` is whether the renderer was reached: a
  // request that failed before it -- an unreadable file, a fetch that timed
  // out -- has no raster half coming.
  void MainFinished(base::expected<void, std::string> main,
                    const CaptureStats& stats,
                    bool rendering) {
    std::optional<Halves> both;
    {
      base::AutoLock lock(lock_);
      main_ = std::move(main);
      stats_ = stats;
      remaining_ -= rendering ? 1 : 2;
      if (remaining_ > 0) {
        return;
      }
      both.emplace(TakeLocked());
    }
    Deliver(std::move(*both));
  }

  void RasterFinished(ShotRenderer::RasterOutcome outcome) {
    std::optional<Halves> both;
    {
      base::AutoLock lock(lock_);
      raster_.emplace(std::move(outcome));
      if (--remaining_ > 0) {
        return;
      }
      both.emplace(TakeLocked());
    }
    Deliver(std::move(*both));
  }

 private:
  friend class base::RefCountedThreadSafe<PipelinedCapture>;
  ~PipelinedCapture() = default;

  struct Halves {
    base::expected<void, std::string> main;
    CaptureStats stats;
    std::optional<ShotRenderer::RasterOutcome> raster;
  };

  Halves TakeLocked() EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    return Halves{std::move(main_), stats_, std::move(raster_)};
  }

  // Both halves are in, taken out from under the lock.
  void Deliver(Halves both) {
    CaptureStats stats = both.stats;
    const std::optional<ShotRenderer::RasterOutcome>& raster = both.raster;
    base::expected<CaptureResult, std::string> result =
        base::unexpected(std::string());
    if (!both.main.has_value()) {
      result = base::unexpected(both.main.error());
    } else if (!both.raster.has_value()) {
      result = base::unexpected("the capture ended without an image");
    } else if (!both.raster->tile.has_value()) {
      result = base::unexpected(both.raster->tile.error());
    } else {
      EncodedTile& tile = *both.raster->tile;
      CaptureResult captured;
      captured.image = std::move(tile.bytes);
      captured.size = tile.size;
      captured.wrote_path = !tile.path.empty();
      result = std::move(captured);
    }
    if (raster.has_value()) {
      stats.raster += raster->raster;
      stats.encode += raster->encode;
    }
    // To the moment the image was ready, which for a handed-over capture is
    // on the lane, after this thread had moved on. `render` keeps its
    // meaning -- everything that was not fetching the document or encoding
    // it -- measured the same way.
    stats.total = base::TimeTicks::Now() - started_;
    stats.render =
        std::max(base::TimeDelta(), stats.total - stats.fetch - stats.encode);

    // CaptureAndDeliver()'s last step: a `path` the engine did not stream
    // into itself.
    if (result.has_value() && !path_.empty() && !result->wrote_path) {
      if (!base::WriteFile(base::FilePath::FromUTF8Unsafe(path_),
                           result->image)) {
        result = base::unexpected("could not write " + path_);
      } else {
        result->image = Bytes();
        result->wrote_path = true;
      }
    }
    std::move(done_).Run(std::move(result), std::move(stats));
  }

  const std::string path_;
  const base::TimeTicks started_;
  CaptureDone done_;

  base::Lock lock_;
  int remaining_ GUARDED_BY(lock_) = 2;
  base::expected<void, std::string> main_ GUARDED_BY(lock_);
  CaptureStats stats_ GUARDED_BY(lock_);
  std::optional<ShotRenderer::RasterOutcome> raster_ GUARDED_BY(lock_);
};

}  // namespace

void CaptureAndDeliverPipelined(ShotRuntime& runtime,
                                const ScreenshotRequest& request,
                                CaptureDone done) {
  auto pending = base::MakeRefCounted<PipelinedCapture>(
      request.path, base::TimeTicks::Now(), std::move(done));
  CaptureStats stats;
  bool rendering = false;
  auto main = WithDocument(
      runtime, request, &stats, std::nullopt,
      [&](RenderInput& input,
          CaptureContext&) -> base::expected<void, std::string> {
        rendering = true;
        // Its outcome, success or failure, arrives through the callback.
        runtime.renderer().RenderPipelined(
            input, request,
            base::BindOnce(&PipelinedCapture::RasterFinished, pending));
        return base::ok();
      });
  if (!rendering) {
    // Failed before there was a document to render. Answered here, so after
    // whatever the lane is still rastering, to keep answers in request order.
    runtime.renderer().DrainRaster();
  }
  pending->MainFinished(std::move(main), stats, rendering);
}

void WarmUp(ShotRuntime& runtime) {
  const base::TimeTicks started = base::TimeTicks::Now();
  ScreenshotRequest request;
  // A file: URL that is never read: `document` supplies the bytes, the way
  // --stdin does, and the URL only gives the page an origin.
  request.file = "file:///shot-warm-up/warm-up.html";
  // Text in the two generic families, bold and regular, with one CJK
  // ideograph that goes through system font fallback; a flex row and a grid,
  // the two layout algorithms most pages start with; a rounded box with a
  // gradient and a shadow, for skia's first blur; an inline image, for the
  // first decode; and no subresources, so nothing waits on anything.
  std::string document =
      "<!doctype html><meta charset=utf-8>"
      "<body style=\"margin:8px;font:14px/1.4 sans-serif\">"
      "<div style=\"display:flex;gap:4px;align-items:center\">"
      "<p style=\"margin:0\">Warm <b>up</b> 预热</p>"
      "<p style=\"margin:0;font:italic 12px serif\">Warm <b>up</b></p></div>"
      "<div style=\"display:grid;grid-template-columns:1fr 1fr;gap:4px\">"
      "<div style=\"height:16px;border-radius:6px;border:1px solid #888;"
      "background:linear-gradient(90deg,#36c,#3c6);"
      "box-shadow:0 2px 6px rgba(0,0,0,.3)\"></div>"
      "<img width=16 height=16 src=\"data:image/png;base64,"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YA"
      "AAAASUVORK5CYII=\"></div>";
  request.width = 160;
  request.height = 80;
  CaptureStats stats;
  auto result = Capture(runtime, request, &stats, std::move(document));
  if (!result.has_value()) {
    // Not fatal: the first real request pays what this would have.
    LOG(WARNING) << "shot: warm-up render failed: " << result.error();
  }
  if (ProfileEnabled()) {
    LOG(INFO) << "shot: profile warm_up="
              << (base::TimeTicks::Now() - started).InMillisecondsF();
  }
}

}  // namespace shot
