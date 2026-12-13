# Source slice

This directory holds the files of `https://chromium.googlesource.com/chromium/deps/libjpeg_turbo` at
`640f254ad0fa03f6b1f29f89b7dd9366f2f6e533` that at least one of the eight engine builds reads
(152 files). It was a gclient DEPS checkout until shotium 0.12.4 and is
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
revisions with `pnpm upstream:sync plan --upstream-prefix third_party/libjpeg_turbo --retained-only`
(apps/docs/upstream-sync-tool.md), which only touches the files kept here.

## Local progressive reader

The private `src/jrows.h` entry points read complete 8-bit progressive
images. It keeps an entropy cursor per scan and applies scans in order
to a bounded group of MCUs so coefficients can be discarded after IDCT.
Each cursor owns its source position, Huffman tables and bit state.
Preserve the order of blocks within each scan. The fast table combines
short AC symbols with their magnitude bits only on this path. Keep the
slow decode for longer codes and refills.

`ShotJpegReadProgressive` fills a whole bitmap. Its batched variant supplies
one or two rows at a time to the thumbnail filter. The callback must finish
reading before it returns, including when only the final row is available.
Both paths must match the ordinary decoder through the last pixel and leave
padding bytes untouched.

The caller still owns the original decompressor. Incomplete input,
restart intervals, unsupported scan layouts, warnings and errors must
fall back without exposing partly decoded rows. Exercise all decode
scales, chroma sampling and both channel orders when updating this code.
