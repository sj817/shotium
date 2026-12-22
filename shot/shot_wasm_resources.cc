// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shot/shot_wasm_resources.h"

#include <algorithm>
#include <map>
#include <utility>

#include "base/files/file_path.h"
#include "base/no_destructor.h"
#include "net/base/mime_util.h"
#include "net/base/net_errors.h"
#include "net/http/http_util.h"

namespace shot {

namespace {

struct Resource {
  std::string mime_type;
  std::string charset;
  std::vector<uint8_t> bytes;
};

std::map<std::string, Resource>& Resources() {
  static base::NoDestructor<std::map<std::string, Resource>> resources;
  return *resources;
}

std::vector<std::string>& Missing() {
  static base::NoDestructor<std::vector<std::string>> missing;
  return *missing;
}

// A fragment names a place inside a resource, not another resource.
std::string KeyFor(const GURL& url) {
  return url.GetWithoutRef().spec();
}

}  // namespace

void AddHostResource(const GURL& url,
                     std::string_view content_type,
                     base::span<const uint8_t> bytes) {
  Resource& resource = Resources()[KeyFor(url)];
  resource.mime_type.clear();
  resource.charset.clear();
  if (!content_type.empty()) {
    bool had_charset = false;
    net::HttpUtil::ParseContentType(content_type, &resource.mime_type,
                                    &resource.charset, &had_charset, nullptr);
  }
  if (resource.mime_type.empty()) {
    // What a server would have said, as nearly as the name allows. A
    // stylesheet that is not called one is refused in standards mode.
    const base::FilePath name(url.ExtractFileName());
    const std::string extension = name.Extension();
    if (extension.size() > 1) {
      net::GetMimeTypeFromExtension(extension.substr(1), &resource.mime_type);
    }
  }
  resource.bytes.assign(bytes.begin(), bytes.end());
}

void ClearHostResources() {
  std::erase_if(Resources(), [](const auto& entry) {
    return !entry.first.starts_with(kHostFontUrlPrefix);
  });
}

namespace {
std::string& UserStyle() {
  static base::NoDestructor<std::string> style;
  return *style;
}
}  // namespace

void SetHostUserStyle(std::string_view css) {
  UserStyle() = std::string(css);
}

const std::string& HostUserStyle() {
  return UserStyle();
}

FetchResult LoadHostResource(const GURL& url) {
  FetchResult result;
  result.final_url = url;
  const auto found = Resources().find(KeyFor(url));
  if (found == Resources().end()) {
    result.net_error = net::ERR_FILE_NOT_FOUND;
    std::string key = KeyFor(url);
    if (std::ranges::find(Missing(), key) == Missing().end()) {
      Missing().push_back(std::move(key));
    }
    return result;
  }
  const Resource& resource = found->second;
  result.http_status = 200;
  result.mime_type = resource.mime_type;
  result.charset = resource.charset;
  result.body.Append(base::span(resource.bytes));
  return result;
}

const std::vector<std::string>& MissingHostResources() {
  return Missing();
}

void ClearMissingHostResources() {
  Missing().clear();
}

}  // namespace shot
