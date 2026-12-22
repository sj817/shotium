// Two things can go wrong with a content fingerprint, and they fail in
// opposite directions. Counting a documentation file is one avoidable build.
// Leaving out something the build reads is a release cut from stale bytes
// that every check passed, because the checks ran on the previous bytes.
// So the membership rules are pinned here path by path, and the
// paths-ignore list engine.yml carries is checked against them on the real
// tree, in both directions.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import test from 'node:test';

import {execa} from 'execa';

import {resolve} from '../lib/repo.ts';
import {type Entry, fingerprint, globToRegExp, isEngineInput, isWasmCheck, isWasmInput, parseLsTree, PATHS_IGNORE, WASM_ONLY} from './fingerprint.ts';

test('what the build reads is an input; what it never reads is not', () => {
  for (const file of [
    'DEPS', 'BUILD.gn', '.gn', '.gitmodules', 'LICENSE', 'shot/BUILD.gn', 'shot/shot_renderer.cc', 'shot/testdata/demos/a.html',
    'build/args/shot.gn', 'third_party/blink/renderer/core/dom/document.cc', 'third_party/boringssl/src',
    'apps/typescript/native/binding.cc', 'apps/c-abi/README.md', 'apps/demo-card/card.html', 'apps/go/main.go', 'apps/rust/Cargo.lock',
    'scripts/build/shards.ts', 'scripts/ci/select-shards.ts', 'scripts/ci/stamp-mtimes.ts', 'scripts/package/platform.ts',
    'scripts/lib/release-artifacts.ts', 'scripts/verify/delivery.ts', 'scripts/package.json', 'scripts/pnpm-lock.yaml',
    '.github/actions/linux-source/action.yml', '.github/workflows/engine-linux.yml', '.github/workflows/check-ffi.yml',
  ]) assert.equal(isEngineInput(file), true, `${file} should be an input`);

  for (const file of [
    'README.md', 'README.zh.md', 'CLAUDE.md', 'AGENTS.md', 'AUTHORS', '.clang-format',
    'apps/typescript/src/index.ts', 'apps/typescript/test/consumer.ts', 'apps/typescript/package.json', 'apps/typescript/README.md',
    'apps/docs/release.md', 'apps/docs/benchmarks/v0.7.3/x/manifest.json', 'apps/benchmark/src/cli.ts', 'apps/benchmark-site/index.md',
    'apps/demo-card/README.md', 'apps/demo-card/card.mjs', 'apps/demo-express/README.md', 'apps/test/render/cases.json',
    'apps/go/README.md', 'apps/python/README.zh.md',
    '.claude/skills/release/SKILL.md', '.github/.gitignore',
    '.github/workflows/checks.yml', '.github/workflows/engine.yml', '.github/workflows/preview.yml', '.github/workflows/publish.yml',
    '.github/workflows/benchmark.yml', '.github/workflows/perf-gate.yml',
    'scripts/docs/hero.ts', 'scripts/perf/ci.ts', 'scripts/tree/trim-tree.ts', 'scripts/lib/perf-gate.ts',
    'scripts/ci/fingerprint.ts', 'scripts/ci/engine-artifacts.ts', 'scripts/ci/dispatch-engines.ts',
    'scripts/build/shards.test.ts', 'scripts/ci/select-shards.test.ts', 'package.json',
  ]) assert.equal(isEngineInput(file), false, `${file} should be ignored`);
});

// One tree, two products: a change to one side alone must not rebuild the
// other, and a change to what they share must rebuild both.
test('the native engines and the WebAssembly module each follow their own files', () => {
  for (const file of [
    'shot/shot_wasm.cc', 'shot/shot_wasm_fonts.h', 'build/args/shot-wasm.gn', 'build/toolchain/wasm/BUILD.gn', 'scripts/build/wasm.ts',
    'base/base_paths_wasm.cc', 'base/system/sys_info_wasm.cc', 'base/threading/platform_thread_wasm.cc',
    'third_party/blink/renderer/platform/fonts/wasm/font_cache_wasm.cc', 'third_party/cppgc/wasm/push_registers_wasm.cc',
    'third_party/blink/renderer/platform/heap/wasm_heap_platform.cc',
  ]) assert.deepEqual([isEngineInput(file), isWasmInput(file)], [false, true], `${file} is the module's alone`);
  for (const file of [
    'apps/typescript/native/binding.cc', 'apps/c-abi/README.md', 'apps/go/main.go', '.github/workflows/engine-linux.yml',
    '.github/workflows/check-ffi.yml', 'build/args/shot-linux.gn', 'build/args/shot-mac.gn', 'scripts/build/engine.ts',
    'scripts/verify/delivery.ts', 'scripts/package/platform.ts', 'shot/testdata/demos/a.html',
  ]) assert.deepEqual([isEngineInput(file), isWasmInput(file)], [true, false], `${file} is the native engines' alone`);
  for (const file of [
    'DEPS', 'BUILD.gn', 'shot/BUILD.gn', 'shot/shot_renderer.cc', 'build/args/shot.gn', 'scripts/build/icu-repack.ts', 'scripts/pnpm-lock.yaml',
    'third_party/blink/renderer/platform/fonts/script_table_fallback.cc', 'third_party/blink/renderer/core/dom/document.cc',
  ]) assert.deepEqual([isEngineInput(file), isWasmInput(file)], [true, true], `${file} is shared`);
  for (const file of ['apps/wasm/index.mjs', 'scripts/verify/wasm.ts', 'scripts/verify/wasm-browser.ts']) {
    assert.deepEqual([isEngineInput(file), isWasmInput(file), isWasmCheck(file)], [false, false, true], `${file} only repeats the comparison`);
  }
  for (const file of ['README.md', 'package.json', 'apps/typescript/package.json', 'apps/docs/wasm.md', '.github/workflows/wasm.yml', 'scripts/package/wasm.ts']) {
    assert.deepEqual([isEngineInput(file), isWasmInput(file)], [false, false], `${file} is neither's`);
  }
});

test('every wasm-only rule still names a file', async () => {
  const {stdout} = await execa('git', ['--no-optional-locks', 'ls-files', '-z', '--full-name'], {cwd: resolve(), stripFinalNewline: false});
  const files = stdout.split('\0').filter(Boolean);
  assert.deepEqual(WASM_ONLY.filter((rule) => !files.some((file) => rule.test(file))), []);
});

// The SDK's version is not in the module's fingerprint by way of wasm.yml,
// which is no input; it is by way of build/wasm.ts, if the two agree.
test('wasm.yml installs the Emscripten build:wasm expects', async () => {
  const yml = /EMSDK_VERSION: (\S+)/.exec(await readFile(resolve('.github/workflows/wasm.yml'), 'utf8'));
  const script = /const sdkVersion = '([^']+)'/.exec(await readFile(resolve('scripts/build/wasm.ts'), 'utf8'));
  assert.ok(yml && script);
  assert.equal(yml[1], script[1]);
});

const tree: Entry[] = [
  {mode: '100644', type: 'blob', id: 'a'.repeat(40), path: 'DEPS'},
  {mode: '100644', type: 'blob', id: 'b'.repeat(40), path: 'README.md'},
  {mode: '100755', type: 'blob', id: 'c'.repeat(40), path: 'shot/run.sh'},
  {mode: '160000', type: 'commit', id: 'd'.repeat(40), path: 'third_party/boringssl/src'},
];

test('the id follows the inputs and nothing else', () => {
  const base = fingerprint(tree);
  assert.match(base.id, /^[0-9a-f]{16}$/);
  assert.equal(base.inputs, 3);
  assert.deepEqual(base.ignored, ['README.md']);

  const edit = (index: number, change: Partial<Entry>) => fingerprint(tree.map((e, i) => (i === index ? {...e, ...change} : e)));
  assert.equal(edit(1, {id: 'e'.repeat(40)}).id, base.id, 'a README edit changes nothing');
  assert.notEqual(edit(0, {id: 'e'.repeat(40)}).id, base.id, 'a DEPS edit changes the id');
  assert.notEqual(edit(2, {mode: '100644'}).id, base.id, 'a mode flip changes the id');
  assert.notEqual(edit(3, {id: 'e'.repeat(40)}).id, base.id, 'a gitlink bump changes the id');
  assert.notEqual(fingerprint(tree.slice(1)).id, base.id, 'a removed input changes the id');
});

test('ls-tree records parse, with tabs and spaces in paths left alone', () => {
  const nul = '\0';
  const listing = [`100644 blob ${'1'.repeat(40)}\tDEPS`, `160000 commit ${'2'.repeat(40)}\tthird_party/x/src`,
    `100644 blob ${'3'.repeat(40)}\tshot/testdata/a b.html`].join(nul) + nul;
  assert.deepEqual(parseLsTree(listing).map((e) => [e.type, e.path]), [['blob', 'DEPS'], ['commit', 'third_party/x/src'], ['blob', 'shot/testdata/a b.html']]);
  assert.throws(() => parseLsTree('garbage' + nul), /unexpected ls-tree record/);
});

test('GitHub globs: * stays in its segment, ** does not', () => {
  assert.ok(globToRegExp('apps/docs/**').test('apps/docs/a/b.md'));
  assert.ok(!globToRegExp('apps/docs/**').test('apps/docs2/a.md'));
  assert.ok(globToRegExp('apps/typescript/*.md').test('apps/typescript/README.zh.md'));
  assert.ok(!globToRegExp('apps/typescript/*.md').test('apps/typescript/src/README.md'));
  assert.ok(globToRegExp('scripts/**/*.test.ts').test('scripts/ci/fingerprint.test.ts'));
  assert.ok(!globToRegExp('scripts/**/*.test.ts').test('scripts/ci/fingerprint.ts'));
  assert.ok(globToRegExp('README.md').test('README.md') && !globToRegExp('README.md').test('apps/README.md'));
});

// The real tree, so that a file added under an ignored directory without a
// matching glob, or a glob that has started to cover an input, shows up in
// the checks run rather than in the next release.
test('engine.yml paths-ignore and the deny rules agree on every tracked file', async () => {
  // The index rather than HEAD, so a file staged for this commit counts.
  const {stdout} = await execa('git', ['--no-optional-locks', 'ls-files', '-z', '--full-name'], {cwd: resolve(), stripFinalNewline: false});
  const files = stdout.split('\0').filter(Boolean);
  const globs = PATHS_IGNORE.map((glob) => ({glob, re: globToRegExp(glob)}));
  const coveredInputs = files.filter((file) => isEngineInput(file) && globs.some((g) => g.re.test(file)));
  assert.deepEqual(coveredInputs, [], 'paths-ignore must never match an engine input');
  const uncoveredIgnored = files.filter((file) => !isEngineInput(file) && !globs.some((g) => g.re.test(file)));
  assert.deepEqual(uncoveredIgnored, [], 'every ignored file needs a paths-ignore glob, or engine.yml starts runs for nothing');
  const idle = globs.filter((g) => !files.some((file) => g.re.test(file))).map((g) => g.glob);
  // Globs for files this PR series adds later are fine; a glob that matches
  // nothing at all otherwise is a typo.
  const pending = ['.github/workflows/refresh.yml', '.agents/**'];
  assert.deepEqual(idle.filter((glob) => !pending.includes(glob)), []);
});

// engine.yml carries the list verbatim; `pnpm ci:fingerprint --paths-ignore`
// regenerates it, and this is what notices when someone edits one side.
test('engine.yml carries exactly the generated paths-ignore block', async () => {
  const yml = await readFile(resolve('.github/workflows/engine.yml'), 'utf8');
  const block = /\n    paths-ignore:\n((?:      - '[^\n]*'\n)+)/.exec(yml);
  assert.ok(block, 'engine.yml has a paths-ignore block');
  const entries = block![1].trim().split('\n').map((line) => line.trim().replace(/^- '(.*)'$/, '$1'));
  assert.deepEqual(entries, PATHS_IGNORE);
});
