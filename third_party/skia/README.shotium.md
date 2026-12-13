# Skia Source Slice

Based on upstream commit `a3e5b88809bb6c178286d008805a1028ca3106f4`.
Maintained directly in the Shotium repository.
Existing local modifications are retained directly in tree; no patch replay
is required. This source selection preserves implementations, headers, GN build
metadata, generators, licenses, and all tracked inputs identified in platform
dependency graphs.
This baseline passed all six platform builds for Shotium 0.6.0 at commit `07ac95e4a85dad12bc7fd8029c5ca229e3e38d9f`.
Refer to `apps/docs/upstream-sync-state.json` and `apps/docs/upstream-sync-0.6.0-validation.md`
for sync scope and validation details.

During a sync, retain the CPU raster paths for repeated blur rows and
axis-aligned gradients. Their rounding, clipping and device-space dither
phase must match ordinary rasterisation across strip boundaries. The Rust
PNG codec also supports bounded scanline batches for static mipmap reduction.
Test single-frame APNG and transparent, odd-sized images when changing it.

Wide A8 masks use the existing runtime AVX2 dispatch. Preserve the scalar
coverage and source-over rounding, including the tail. Raster snapshots
pack just the selected pixels from each row. When a large mipmap is missing
from the shared cache, the first strip builds it and the others look up the
full image key again. Generate lazy pixels before entering that lock. For
even-width RGBA/BGRA inputs the vector mip filter rounds down once, after
both axes, including the three-tap vertical filter for odd heights.

A draw requesting only the first few mip levels may limit construction
to that prefix. A subsequent draw needing a deeper level must obtain it.
The four-row A8 box blur keeps the scalar delayed sums and final rounding,
including the extra delay for even widths. Test repeated rows, partial
groups and large radii. Vector unpremultiplication must match the original
float operation order for every alpha, channel order and in-place tail.
