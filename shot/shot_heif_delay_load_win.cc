// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <windows.h>

#include <delayimp.h>

#include <string_view>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/path_service.h"

namespace {

FARPROC WINAPI LoadHeifBesideShotium(unsigned notification,
                                    DelayLoadInfo* info) {
  if (notification != dliNotePreLoadLibrary ||
      std::string_view(info->szDll) != "heif.dll") {
    return nullptr;
  }

  // C ABI clients can load shotium.dll by absolute path from their own process.
  // Windows otherwise looks beside that process's executable for dependencies.
  base::FilePath directory;
  if (!base::PathService::Get(base::DIR_MODULE, &directory)) {
    return nullptr;
  }
  const auto heif = directory.Append(FILE_PATH_LITERAL("heif.dll"));
  return reinterpret_cast<FARPROC>(::LoadLibraryExW(
      heif.value().c_str(), nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
}

}  // namespace

extern "C" const PfnDliHook __pfnDliNotifyHook2 = LoadHeifBesideShotium;
