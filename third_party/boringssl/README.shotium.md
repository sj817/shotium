# Source slice

`src/` holds the files of `https://boringssl.googlesource.com/boringssl` at
`f00ee8085f98bcca5991926ea0c6383068ee6d2a` that at least one of the eight engine builds reads
(746 files). It was a gclient DEPS checkout until shotium 0.12.4 and is
now maintained directly in this repository; there is no DEPS entry, gitlink
or patch to replay.

The set is the union of the build graphs every engine workflow exports
(`pnpm graph:export`: ninja inputs, `-t graph` nodes, reachable deps-log
entries, depfiles, jumbo sources, gn's build.ninja.d) for Windows, macOS and
Linux glibc/musl on x64 and arm64, plus the three 32-bit fiat sources the
WebAssembly engine reads, closed over the rules in
`scripts/tree/trim-tree.ts` (Python packages around a kept script, licence
files and .gitignore in every ancestor directory).

A build that starts reading a file outside the set fails with a missing
include or input; take that file from the upstream repository at the
revision above. To move to a newer upstream, fetch it and compare the two
revisions with `pnpm upstream:sync plan --upstream-prefix third_party/boringssl/src --retained-only`
(apps/docs/upstream-sync-tool.md), which only touches the files kept here.
