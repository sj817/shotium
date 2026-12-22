// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_url_loader.h"

#include <string>
#include <utility>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/numerics/safe_conversions.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "net/base/filename_util.h"
#include "net/base/net_errors.h"
#include "net/http/http_request_headers.h"
#include "services/network/public/cpp/resource_request.h"
#include "shot/shot_capture_context.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/platform/web_url.h"
#include "third_party/blink/public/platform/web_url_error.h"
#include "third_party/blink/public/platform/web_url_response.h"
#include "third_party/blink/renderer/platform/loader/fetch/url_loader/url_loader_client.h"
#include "third_party/blink/renderer/platform/network/mime/mime_type_registry.h"
#include "third_party/blink/renderer/platform/weborigin/kurl.h"
#include "third_party/blink/renderer/platform/weborigin/security_origin.h"
#include "third_party/blink/renderer/platform/wtf/shared_buffer.h"
#include "third_party/blink/renderer/platform/wtf/text/wtf_string.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_ASMJS)
#include "shot/shot_wasm_resources.h"
#endif

namespace shot {

struct LocalFile {
  GURL url;
  base::FilePath path;
  blink::SegmentedBuffer contents;
  int error = net::OK;
};

namespace {

// The MIME type a file: response should claim, from its extension. Blink will
// sniff the bytes for images anyway, but stylesheets and fonts are dispatched
// on the declared type, so getting this wrong silently drops them.
blink::String MimeTypeForPath(const base::FilePath& path) {
  const base::FilePath::StringType ext = path.FinalExtension();
  if (ext.empty()) {
    return blink::String();
  }
  // FinalExtension() keeps the leading dot.
  const std::string without_dot =
      base::FilePath(ext).AsUTF8Unsafe().substr(1);
  return blink::MIMETypeRegistry::GetWellKnownMIMETypeForExtension(
      blink::String::FromUtf8(without_dot));
}

// Read straight into the buffer that Blink will own. A spare byte lets a
// regular file finish in a single read. Unknown lengths and growing files
// use further blocks without reallocating the bytes already read.
bool ReadFileBody(const base::FilePath& path, blink::SegmentedBuffer& body) {
  base::File file(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    return false;
  }
  constexpr blink::wtf_size_t kBlock = 1u << 20;
  constexpr blink::wtf_size_t kMaxBlock = 16u << 20;
  const int64_t size = file.GetLength();
  // WebP demuxing needs a contiguous block. Bound this optimization as
  // the file may shrink between the size check and the first read.
  const bool whole_webp = size >= kMaxBlock && size <= (64 << 20) &&
                          path.MatchesFinalExtension(FILE_PATH_LITERAL(".webp"));
  blink::wtf_size_t capacity = size > 0 ? kMaxBlock : 64u << 10;
  if ((size > 0 && size < kMaxBlock) || whole_webp) {
    capacity = base::checked_cast<blink::wtf_size_t>(size + 1);
  }
  for (;;) {
    auto chunk = blink::Vector<char>::CreateForOverwrite(capacity);
    auto n = file.ReadAtCurrentPos(base::as_writable_byte_span(chunk));
    if (!n) {
      return false;
    }
    chunk.Shrink(base::checked_cast<blink::wtf_size_t>(*n));
    if (*n < capacity / 2) {
      chunk.ShrinkToReasonableCapacity();
    }
    body.Append(std::move(chunk));
    if (*n < capacity) {
      return true;
    }
    capacity = kBlock;
  }
}

std::unique_ptr<LocalFile> ReadLocalFile(const GURL& url) {
  auto file = std::make_unique<LocalFile>();
  file->url = url;
  if (!url.SchemeIsFile()) {
    file->error = net::ERR_DISALLOWED_URL_SCHEME;
  } else if (!net::FileURLToFilePath(url, &file->path)) {
    file->error = net::ERR_INVALID_URL;
  } else if (!ReadFileBody(file->path, file->contents)) {
    file->error = net::ERR_FILE_NOT_FOUND;
  }
  return file;
}

bool MakeFileResponse(const LocalFile& file,
                      blink::WebURLResponse& response,
                      std::optional<blink::WebURLError>& error) {
  const GURL& url = file.url;
  const auto& contents = file.contents;
  CaptureContext* capture = CaptureContext::Current();
  if (file.error != net::OK) {
    if (url.SchemeIsFile()) {
      LOG(INFO) << "shot: load FAILED (unreadable) " << url.spec();
      if (capture) {
        capture->RecordResource(/*from_cache=*/false, /*failed=*/true, 0);
      }
    }
    error = blink::WebURLError(file.error, blink::WebURL(blink::KURL(url)));
    return false;
  }
  if (capture) {
    capture->RecordResource(/*from_cache=*/false, /*failed=*/false,
                            static_cast<int64_t>(contents.size()));
  }

  response = blink::WebURLResponse(blink::WebURL(blink::KURL(url)));
  const blink::String mime_type = MimeTypeForPath(file.path);
  response.SetMimeType(blink::WebString(mime_type));
  response.SetHttpStatusCode(200);
  response.SetExpectedContentLength(
      static_cast<int64_t>(contents.size()));
  LOG(INFO) << "shot: load ok " << url.spec() << " (" << contents.size()
            << " bytes, " << mime_type.Utf8() << ")";
  return true;
}

// Turns what //net reports into what blink's fetch expects.
//
// The URL is the one the bytes actually came from, after redirects. blink is
// never told about the redirect chain -- ShotFetch follows it internally -- so
// this is the only place the final URL is communicated, and a stylesheet
// resolving its relative url() references depends on it being right.
blink::WebURLResponse BuildHttpResponse(const FetchResult& result) {
  blink::WebURLResponse response(blink::WebURL(blink::KURL(result.final_url)));
  response.SetHttpStatusCode(result.http_status);
  response.SetMimeType(blink::WebString::FromUtf8(result.mime_type));
  response.SetTextEncodingName(blink::WebString::FromUtf8(result.charset));
  response.SetExpectedContentLength(static_cast<int64_t>(result.body.size()));
  response.SetEncodedBodyLength(result.body.size());
  response.SetWasCached(result.was_cached);
  response.SetNetworkAccessed(!result.was_cached);

  if (result.headers) {
    response.SetHttpStatusText(
        blink::WebString::FromUtf8(result.headers->GetStatusText()));
    // Every header, verbatim. blink reads more of them than it looks like:
    // Content-Type decides which parser runs, Cache-Control and friends decide
    // whether a second use of the same URL reuses the Resource, and
    // Access-Control-Allow-Origin decides whether a cross-origin font is
    // usable.
    size_t iter = 0;
    std::string name;
    std::string value;
    while (result.headers->EnumerateHeaderLines(&iter, &name, &value)) {
      response.AddHttpHeaderField(blink::WebString::FromUtf8(name),
                                  blink::WebString::FromUtf8(value));
    }
  }
  return response;
}

bool IsNetworkScheme(const GURL& url) {
  return url.SchemeIs(url::kHttpScheme) || url.SchemeIs(url::kHttpsScheme);
}

// Which origin a request is attributed to, for the cache and cookie
// partitions. The initiator is what blink filled in; falling back to the
// request's own origin keeps a request that arrives without one in its own
// partition rather than in everybody's.
url::Origin InitiatorFor(const network::ResourceRequest& request) {
  if (request.request_initiator.has_value() &&
      !request.request_initiator->opaque()) {
    return *request.request_initiator;
  }
  return url::Origin::Create(request.url);
}

// Every terminal outcome of a subresource -- delivered, refused or failed --
// goes through here. The wait loop in shot_renderer.cc pumps the message loop
// with a 10 ms watchdog and otherwise only learns that something happened when
// it is told, so a resource that finishes without saying so costs a full
// watchdog slice (15.6 ms in practice, the Windows system tick) even though
// blink was ready immediately. ShotFetch::Finish() already reports http(s)
// fetches, but that is the fetch completing rather than blink consuming the
// body, and a file: resource never goes through ShotFetch at all -- which is
// why an ordinary page with two local images waited ~10 ms for nothing.
void NotifyCaptureProgress() {
  if (CaptureContext* capture = CaptureContext::Current()) {
    capture->NotifyProgress();
  }
}

// Finishing destroys the loader and may schedule further resources. Wake
// the wait loop after those requests have been registered.
void FinishBody(blink::URLLoaderClient* client, int64_t size) {
  client->DidFinishLoading(base::TimeTicks::Now(), size,
                           static_cast<uint64_t>(size), size);
  NotifyCaptureProgress();
}

}  // namespace

LocalFileQueue::LocalFileQueue() = default;
LocalFileQueue::~LocalFileQueue() = default;

void LocalFileQueue::Push(const GURL& url, Reply reply) {
  requests_.emplace_back(url, std::move(reply));
  if (requests_.size() == 1) {
    // Never call the client from LoadAsynchronously. A page with just one
    // stylesheet pays only the original post back to the engine thread.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&LocalFileQueue::ReadFirst, this));
  }
}

void LocalFileQueue::ReadFirst() {
  Deliver(requests_.front().second.IsCancelled()
              ? nullptr
              : ReadLocalFile(requests_.front().first));
}

void LocalFileQueue::Deliver(std::unique_ptr<LocalFile> file) {
  Reply reply = std::move(requests_.front().second);
  requests_.pop_front();
  while (!requests_.empty() && requests_.front().second.IsCancelled()) {
    requests_.pop_front();
  }
  if (!requests_.empty()) {
    // Only file I/O and a private byte buffer cross threads. Request
    // accounting, callbacks, and dispatch of the next read stay serialized.
    if (!base::ThreadPool::PostTaskAndReplyWithResult(
            FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
            base::BindOnce(&ReadLocalFile, requests_.front().first),
            base::BindOnce(&LocalFileQueue::Deliver, this))) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&LocalFileQueue::ReadFirst, this));
    }
  }
  if (file) {
    std::move(reply).Run(std::move(file));
  }
}

ShotURLLoader::ShotURLLoader(scoped_refptr<LocalFileQueue> files)
    : files_(std::move(files)) {}
ShotURLLoader::~ShotURLLoader() = default;

void ShotURLLoader::LoadSynchronously(
    std::unique_ptr<network::ResourceRequest> request,
    scoped_refptr<const blink::SecurityOrigin> top_frame_origin,
    bool download_to_blob,
    bool no_mime_sniffing,
    base::TimeDelta timeout_interval,
    blink::URLLoaderClient* client,
    blink::WebURLResponse& response,
    std::optional<blink::WebURLError>& error,
    scoped_refptr<blink::SharedBuffer>& data,
    int64_t& encoded_data_length,
    uint64_t& encoded_body_length,
    scoped_refptr<blink::BlobDataHandle>& downloaded_blob) {
  const GURL url = request->url;

  if (url.SchemeIsFile()) {
    auto file = ReadLocalFile(url);
    if (MakeFileResponse(*file, response, error)) {
      auto& body = file->contents;
      encoded_data_length = static_cast<int64_t>(body.size());
      encoded_body_length = body.size();
      data = blink::SharedBuffer::Create(std::move(body));
    }
    return;
  }
  if (IsNetworkScheme(url)) {
#if BUILDFLAG(IS_ASMJS)
    // No network there; see shot_wasm_resources.h.
    FetchResult result = LoadHostResource(url);
#else
    // A nested run loop, because the caller is blocked on this returning and
    // //net has nowhere else to run. blink asks for a synchronous load only for
    // synchronous XHR and a couple of import paths -- all script-driven, and
    // there is no script in this binary -- so this exists to be correct rather
    // than to be fast.
    base::RunLoop run_loop(base::RunLoop::Type::kNestableTasksAllowed);
    FetchResult result;
    ShotFetch fetch;
    fetch.Start(url, request->headers, InitiatorFor(*request),
                base::BindOnce(
                    [](base::RunLoop* loop, FetchResult* out, FetchResult in) {
                      *out = std::move(in);
                      loop->Quit();
                    },
                    &run_loop, &result));
    run_loop.Run();
#endif

    if (result.net_error != net::OK) {
      error =
          blink::WebURLError(result.net_error, blink::WebURL(blink::KURL(url)));
      return;
    }
    response = BuildHttpResponse(result);
    encoded_data_length = static_cast<int64_t>(result.body.size());
    encoded_body_length = result.body.size();
    data = blink::SharedBuffer::Create(std::move(result.body));
  } else {
    // data: never reaches a loader -- blink decodes it inline -- so anything
    // that gets here and is neither a file nor a network URL is a scheme this
    // binary does not implement. Saying so is the honest answer; returning an
    // empty 200 would produce a page that renders wrong with nothing to point
    // at.
    error = blink::WebURLError(net::ERR_DISALLOWED_URL_SCHEME,
                               blink::WebURL(blink::KURL(url)));
    return;
  }
}

void ShotURLLoader::LoadAsynchronously(
    std::unique_ptr<network::ResourceRequest> request,
    scoped_refptr<const blink::SecurityOrigin> top_frame_origin,
    bool no_mime_sniffing,
    blink::URLLoaderClient* client) {
  const GURL url = request->url;
  LOG(INFO) << "shot: request " << url.spec();

  if (IsNetworkScheme(url)) {
    // ShotFetch already answers asynchronously, so unlike the file path there
    // is no need to post: the client cannot be called back before this returns.
#if BUILDFLAG(IS_ASMJS)
    // No network there: the host supplied the bytes before the capture, or
    // the request fails. Answered from a task, as a fetch is, because blink
    // does not expect the reply inside the call that asked.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ShotURLLoader::OnFetched,
                                  weak_factory_.GetWeakPtr(), client,
                                  LoadHostResource(url)));
#else
    fetch_ = std::make_unique<ShotFetch>();
    fetch_->Start(url, request->headers, InitiatorFor(*request),
                  base::BindOnce(&ShotURLLoader::OnFetched,
                                 weak_factory_.GetWeakPtr(), client));
#endif
    return;
  }

  files_->Push(url, base::BindOnce(&ShotURLLoader::DeliverFile,
                                   weak_factory_.GetWeakPtr(), client));
}

void ShotURLLoader::DeliverFile(blink::URLLoaderClient* client,
                                std::unique_ptr<LocalFile> file) {
  blink::WebURLResponse response;
  auto& contents = file->contents;
  std::optional<blink::WebURLError> error;
  if (!MakeFileResponse(*file, response, error)) {
    client->DidFail(*error, base::TimeTicks::Now(), 0, 0, 0);
    NotifyCaptureProgress();
    return;
  }
  const int64_t size = static_cast<int64_t>(contents.size());
  const base::WeakPtr<ShotURLLoader> self = weak_factory_.GetWeakPtr();
  if (contents.empty()) {
    client->DidReceiveResponse(response, mojo::ScopedDataPipeConsumerHandle());
  } else {
    client->DidReceiveResponse(response, std::move(contents));
  }
  if (self) {
    FinishBody(client, size);
  }
}

void ShotURLLoader::OnFetched(blink::URLLoaderClient* client,
                              FetchResult result) {
  if (result.net_error != net::OK) {
    LOG(INFO) << "shot: load FAILED " << result.final_url.spec() << " ("
              << net::ErrorToShortString(result.net_error) << ")";
    client->DidFail(
        blink::WebURLError(result.net_error,
                           blink::WebURL(blink::KURL(result.final_url))),
        base::TimeTicks::Now(), 0, 0, 0);
    NotifyCaptureProgress();
    return;
  }
  LOG(INFO) << "shot: load ok " << result.final_url.spec() << " ("
            << result.body.size() << " bytes, " << result.mime_type
            << (result.was_cached ? ", from cache" : "") << ")";
  // Header or body processing can cancel the request and destroy this loader.
  // Get the response length before moving its storage, and hand back the
  // fetch charge only after Blink has taken ownership (or rejected the load).
  const int64_t size = static_cast<int64_t>(result.body.size());
  const base::WeakPtr<ShotURLLoader> self = weak_factory_.GetWeakPtr();
  auto response = BuildHttpResponse(result);
  if (result.body.empty()) {
    client->DidReceiveResponse(response, mojo::ScopedDataPipeConsumerHandle());
  } else {
    client->DidReceiveResponse(response, std::move(result.body));
  }
  if (!self) {
    return;
  }
  result.charge.Release();
  FinishBody(client, size);
}

scoped_refptr<base::SingleThreadTaskRunner>
ShotURLLoader::GetTaskRunnerForBodyLoader() {
  return base::SingleThreadTaskRunner::GetCurrentDefault();
}

}  // namespace shot
