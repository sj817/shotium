# Source slice

`src/` holds the files of `https://chromium.googlesource.com/webm/libwebp` at
`b43b2caa710c0c997c066cb32c7fea1391fad70a` that at least one of the eight engine builds reads
(177 files). It was a gclient DEPS checkout until shotium 0.12.4 and is
now maintained directly in this repository; there is no DEPS entry, gitlink
or patch to replay.

The set is the union of the build graphs every engine workflow exports
(`pnpm graph:export`: ninja inputs, `-t graph` nodes, reachable deps-log
entries, depfiles, jumbo sources, gn's build.ninja.d) for Windows, macOS and
Linux glibc/musl on x64 and arm64, closed over the rules in
`scripts/tree/trim-tree.ts` (Python packages around a kept script, licence
files and .gitignore in every ancestor directory).

A build that starts reading a file outside the set fails with a missing
include or input; take that file from the upstream repository at the
revision above. To move to a newer upstream, fetch it and compare the two
revisions with `pnpm upstream:sync plan --upstream-prefix third_party/libwebp/src --retained-only`
(apps/docs/upstream-sync-tool.md), which only touches the files kept here.

## Local decoder paths

The private `src/src/dec/output_rows.h` entry point sends complete static
frames to the renderer as batches of unscaled N32 rows. The decoder checks
the expected dimensions before the first callback. Most paths use a
32-row buffer. Little-endian lossless BGRA output can borrow the transform
cache or unchanged history directly. Premultiply only the transform cache
after saving the predictor's top row. A lossy batch
can include 16 macroblock rows, eight deblocking rows and one pending row
from the fancy upsampler. Preserve that last row of alpha for unfiltering
and upsampling. Preprocessed alpha uses the full plane. The alpha decoder
owns that allocation, so frame scratch has no second copy.

The lossless decoder uses a sliding history for both 32-bit colors and
8-bit palette indices. The largest distance prefix present across all used
Huffman groups bounds linear copies. Retain at least 16 rows for 2D codes
and pending transforms, leave space for a 4096-pixel copy, and update the
color cache before sliding. Keep the full allocation for incremental reads
that can rewind to a checkpoint. Transform metadata has its own storage.

Compare decoded rows and complete rendered pixels against the full-frame
decoder with odd sizes, alpha filtering, partial last blocks, long copies
across window boundaries, truncated frames and dimension mismatches.
`pnpm verify:serve` also checks the rendered path against
`SHOT_STREAM_WEBP=0` with thumbnail history disabled.

## Local encoder paths

Shotium adds a private header at `src/src/enc/picture_csp_enc.h`. Its row
importer converts complete chroma rows into disjoint spans of a preallocated
YUV(A) picture. Keep alpha weighting and odd right and bottom edges in sync
with the full-picture importer.

`WebPEncodeLosslessInPlace` consumes an exclusively owned ARGB raster.
Its method-0 path can use the raster as transform storage. For larger
non-palette pictures it searches a bounded table of recent pixel sequences
and verifies every match before emitting a reference. Preserve the input
contract of the public `WebPEncode` entry point and the alpha substream.

In lossy method 2 the final pass can reuse the prediction modes chosen for
the statistics pass. It still quantizes and writes each macroblock in order.
Keep the normal pass for repeated trials, target searches and progress
callbacks. Exercise both skipped and coded blocks and compare encoded bytes
when changing these mode decisions.

For an owned raster the method-0 matcher also handles indexed images.
Row-local literal spans refer to the transformed pixels until coding
finishes. Split long spans before the reference length overflows. Both
histogram collection and token emission must visit every literal.
For large streams the encoder calculates the RIFF length from the
Huffman codes and extra bits and drains whole words in batches. The
writer must receive the final partial byte and any RIFF padding once.
Exercise palette sizes around packing boundaries, incompressible pixels,
alpha, very long rows and writer failures.
