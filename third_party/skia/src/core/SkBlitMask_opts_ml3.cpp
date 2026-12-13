// Copyright 2026 The Shot Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "include/private/SkFeatures.h"
#include "src/core/SkBlitMask.h"
#include "src/core/SkOptsTargets.h"

#if defined(SK_CPU_X86) && !defined(SK_ENABLE_OPTIMIZE_SIZE)

#define SK_OPTS_TARGET SK_OPTS_TARGET_ML3
#include "src/opts/SkOpts_SetTarget.h"

#include "src/opts/SkBlitMask_opts.h"

#include "src/opts/SkOpts_RestoreTarget.h"

namespace SkOpts {
    void Init_BlitMask_ml3() {
        blit_mask_d32_a8 = ml3::blit_mask_d32_a8;
    }
}  // namespace SkOpts

#endif
