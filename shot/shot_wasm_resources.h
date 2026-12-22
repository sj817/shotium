// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef SHOT_SHOT_WASM_RESOURCES_H_
#define SHOT_SHOT_WASM_RESOURCES_H_

#include <stdint.h>

#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "shot/shot_fetch.h"
#include "url/gurl.h"

namespace shot {

// What a document may reference, in a WebAssembly instance: bytes its host
// supplied under the URL they would have been fetched from.
//
// The instance has no sockets, and a call into it cannot wait while its host
// fetches something. So a capture is given its subresources beforehand, and
// one it asks for that is not here fails the way a missing file does. Those
// URLs are kept, for a host that wants to fetch them and capture again.

// Supplies `bytes` for `url`, replacing what was there. `content_type` is a
// Content-Type header value; empty means guess from the URL's extension.
void AddHostResource(const GURL& url,
                     std::string_view content_type,
                     base::span<const uint8_t> bytes);
// Forgets them all, but not the declared web fonts, which are under
// kHostFontUrlPrefix and belong to the instance.
inline constexpr std::string_view kHostFontUrlPrefix =
    "https://fonts.shotium.invalid/";
void ClearHostResources();

// CSS every document gets as a user style sheet.
void SetHostUserStyle(std::string_view css);
const std::string& HostUserStyle();

// The answer to a request for `url`, in the form a network fetch gives it.
FetchResult LoadHostResource(const GURL& url);

// The URLs asked for and not supplied, since they were last cleared.
const std::vector<std::string>& MissingHostResources();
void ClearMissingHostResources();

}  // namespace shot

#endif  // SHOT_SHOT_WASM_RESOURCES_H_
