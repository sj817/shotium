import {createHash} from 'node:crypto';
import {defineConfig, type UserConfig} from 'tsdown';

// Keep every entry directly in dist/. Addon and daemon resolution starts
// in that directory. Preserve source locations for errors in user reports.
const shared = {
  outDir: 'dist',
  platform: 'node',
  target: 'node18',
  sourcemap: true,
  // npm includes src/. Point maps there instead of embedding each shared
  // source again in both the public entry and the daemon.
  outputOptions: {sourcemapExcludeSources: true},
  clean: true,
  minify: false,
  treeshake: true,
} satisfies UserConfig;

export default defineConfig([
  {
    ...shared,
    entry: ['src/index.ts'],
    format: 'cjs',
    shims: true,
    outExtensions: () => ({js: '.cjs', dts: '.d.cts'}),
    dts: {sourcemap: true},
    // Requiring an ES module brings up a second loader on a cold CJS
    // process. Build the implementation once. A native ES entry shares
    // the same constructors, default object, runtime and daemon client.
    plugins: [{
      name: 'shotium-esm-entry',
      generateBundle(_options, bundle) {
        const entry = bundle['index.cjs'];
        if (entry?.type !== 'chunk') return;
        const names = entry.exports.filter(name => name !== 'default');
        // The package evidence fingerprints index.js. Keep the actual
        // implementation covered even if the export names do not change.
        const digest = createHash('sha256').update(entry.code).digest('hex');
        // Share declarations so the private fields of Runtime carry the
        // same type identity across both module systems.
        this.emitFile({
          type: 'asset',
          fileName: 'index.d.ts',
          source: [
            "export * from './index.cjs';",
            "declare const api: typeof import('./index.cjs').default;",
            'export default api;',
            '',
          ].join('\n'),
        });
        this.emitFile({
          type: 'asset',
          fileName: 'index.js',
          source: [
            `// index.cjs SHA-256 ${digest}`,
            "import api from './index.cjs';",
            `export const {${names.join(', ')}} = api;`,
            'export default api.default;',
            '',
          ].join('\n'),
        });
      },
    }],
  },
  {
    ...shared,
    entry: ['src/daemon_main.ts', 'src/cli.ts'],
    format: 'esm',
    // The CLI is a client of the same public entry. It uses top-level
    // await. The daemon runs in its own process, spawned by filename.
    deps: {neverBundle: ['./index.js']},
    outExtensions: () => ({js: '.js'}),
    dts: false,
  },
]);
