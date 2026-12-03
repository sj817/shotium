// Exercise the shipped C ABI from five real language runtimes, including failure
// stats and Unicode paths. Compare bytes against the separately supplied CLI from that same build.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {copyFileSync, existsSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import path from 'node:path';
import {cac} from 'cac';
import {execa} from 'execa';
import {globSync} from 'tinyglobby';
import {heifFixtureHtml} from '../lib/heif-fixture.ts';
import {exeName, resolve} from '../lib/repo.ts';

// The page every demo renders, at the viewport its README and the recorded CLI
// session use. The demos hard-code the same viewport, which is what makes
// "identical to the CLI" a byte comparison rather than a resemblance.
const FIXTURE = 'apps/demo-card/card.html';
const VIEWPORT = ['--width', '720', '--height', '380'];

interface Options {
  cli: string;
  libraryDir: string;
  output: string;
  languages: string;
  maven: string;
  sourceDir?: string;
  requireHeif?: boolean;
}

async function main(options: Options): Promise<void> {
  // A Maven given as a path is relative to the repository root like every other
  // path here; a bare name is looked up on PATH.
  const maven = /[\\/]/.test(options.maven) ? resolve(options.maven) : options.maven;
  const directory = resolve(options.libraryDir);
  const output = resolve(options.output);
  mkdirSync(output, {recursive: true});
  const fixtureDirectory = path.join(output, 'Unicode 路径');
  mkdirSync(fixtureDirectory, {recursive: true});
  const fixture = path.join(fixtureDirectory, 'card 示例.html');
  copyFileSync(resolve(FIXTURE), fixture);
  const win = process.platform === 'win32';
  const suffix = win ? '.exe' : '';
  const library = path.join(directory, win ? 'shotium.dll' : process.platform === 'darwin' ? 'libshotium.dylib' : 'libshotium.so');
  const run = (command: string, args: string[], cwd?: string) => execa(command, args, {cwd, timeout: 300000, env: {DOTNET_NOLOGO: '1'}});
  // Builds stream to the log: a demo that compiles to the wrong place says
  // so in its own output, which a captured pipe would swallow.
  const build = (command: string, args: string[], cwd?: string) => execa(command, args, {cwd, timeout: 300000, env: {DOTNET_NOLOGO: '1'}, stdio: 'inherit'});
  const baseline = path.join(output, 'cli.png');
  await run(resolve(options.cli), ['--file', fixture, ...VIEWPORT, '-o', baseline]);
  const hash = (file: string) => createHash('sha256').update(readFileSync(file)).digest('hex');
  const expected = hash(baseline);
  const heifFixture = path.join(fixtureDirectory, 'heif.html');
  let expectedHeif: string | undefined;
  if (options.requireHeif) {
    assert.ok(existsSync(path.join(directory, 'HEIF-NOTICES.txt')), 'C ABI must include the HEIF runtime');
    writeFileSync(heifFixture, heifFixtureHtml());
    const heifBaseline = path.join(output, 'cli-heif.png');
    await run(resolve(options.cli), ['--file', heifFixture, ...VIEWPORT, '-o', heifBaseline]);
    expectedHeif = hash(heifBaseline);
  }
  const results: {language: string; imageSha256: string; failureStats: boolean}[] = [];
  const languages = options.languages.split(',');
  if (options.sourceDir && languages.length !== 1) throw new Error('--source-dir applies to exactly one --languages entry');
  for (const language of languages) {
    // A demo lives in apps/<language>; an extracted language 7z archive is that same
    // directory under another name, which is all --source-dir points at.
    const source = (...parts: string[]) => options.sourceDir ? resolve(options.sourceDir, ...parts) : resolve('apps', language, ...parts);
    let command: string;
    let args: string[] = [];
    switch (language) {
      case 'python':
        command = win ? 'python' : 'python3';
        args = [source('screenshot.py')];
        break;
      case 'go':
        command = path.join(output, `go-demo${suffix}`);
        await build('go', ['build', '-mod=readonly', '-o', command, '.'], source());
        break;
      case 'rust':
        await build('cargo', ['build', '--release', '--locked', '--manifest-path', source('Cargo.toml')]);
        command = source('target', 'release', `shotium-demo${suffix}`);
        break;
      case 'csharp': {
        await build('dotnet', ['build', source('ShotiumDemo.csproj'), '-c', 'Release', '--nologo']);
        command = 'dotnet';
        // Newer SDKs put a runtime identifier into the output path
        // (bin/linux-arm64/Release/net8.0/); older ones do not. Find it.
        const built = globSync('bin/**/Release/net8.0/ShotiumDemo.dll', {cwd: source(), absolute: true});
        if (built.length !== 1) {
          throw new Error(`csharp: expected one built ShotiumDemo.dll, found ${built.length}; bin holds ${globSync('**/*', {cwd: source('bin'), onlyFiles: true}).join(', ') || 'nothing'}`);
        }
        args = [built[0]];
        break;
      }
      case 'java':
        if (win) {
          // mvn.cmd re-parses its arguments through cmd.exe; hand them over via
          // PowerShell instead, so spaces and Unicode survive both launchers.
          await execa('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
            '& $env:SHOT_MAVEN -f $env:SHOT_POM package dependency:copy-dependencies -B -q; if (-not $?) { exit 1 }; exit $LASTEXITCODE'], {
            timeout: 300000, env: {SHOT_MAVEN: path.normalize(maven), SHOT_POM: source('pom.xml')},
          });
        } else {
          await run(maven, ['-f', source('pom.xml'), 'package', 'dependency:copy-dependencies', '-B', '-q']);
        }
        command = 'java';
        args = ['-cp', `${source('target', 'classes')}${path.delimiter}${source('target', 'dependency', '*')}`, 'ShotiumDemo'];
        break;
      default: throw new Error(`unknown language: ${language}`);
    }
    const png = path.join(output, `${language}.png`);
    const captureArgs = (input: string, destination: string) => {
      if (language !== 'java') return [...args, directory, input, destination];
      const config = path.join(output, 'java-config.json');
      writeFileSync(config, JSON.stringify({libraryDir: directory, input, output: destination}));
      return [...args, '--config', config];
    };
    const success = await run(command, captureArgs(fixture, png));
    assert.equal(hash(png), expected, `${language}: image differs from CLI`);
    assert.match(success.stdout, /"timing"/, `${language}: missing success stats`);
    if (expectedHeif) {
      const heifPng = path.join(output, `${language}-heif.png`);
      await run(command, captureArgs(heifFixture, heifPng));
      assert.equal(hash(heifPng), expectedHeif, `${language}: HEIF image differs from CLI`);
      console.log(`PASS ${language}: HEIF rendering matches the CLI`);
    }
    const failedOutput = path.join(output, `${language}-failure-${process.pid}.png`);
    const failure = await execa(command, captureArgs(path.join(fixtureDirectory, 'missing.html'), failedOutput), {timeout: 30000, reject: false});
    assert.notEqual(failure.exitCode, 0, `${language}: missing file succeeded`);
    assert.match(failure.stderr, /capture failed \(2\)/, `${language}: missing capture error`);
    assert.match(failure.stdout, /"timing"/, `${language}: missing failure stats`);
    assert.equal(existsSync(failedOutput), false, `${language}: wrote an image on failure`);
    results.push({language, imageSha256: expected, failureStats: true});
    console.log(`PASS ${language}: CLI-identical image, Unicode input, capture error and failure stats`);
  }
  writeFileSync(path.join(output, 'report.json'), JSON.stringify({platform: process.platform, arch: process.arch, cli: resolve(options.cli), cliSha256: hash(resolve(options.cli)), library, librarySha256: hash(library), results}, null, 2) + '\n');
}

const cli = cac('pnpm verify:ffi');
cli.command('', 'verify C ABI language demos; paths resolve against the repository root')
    .option('--cli <file>', 'CLI executable from the same build, separate from the C ABI directory', {default: 'out/Shot/' + exeName})
    .option('--library-dir <dir>', 'extracted C ABI delivery or engine build', {default: 'out/Shot'})
    .option('--output <dir>', 'evidence directory', {default: 'out/ffi-check'})
    .option('--source-dir <dir>', 'one language demo directory, such as an extracted language 7z archive (default apps/<language>)')
    .option('--require-heif', 'verify a static HEIC and the first frame of a HEIF sequence')
    .option('--languages <list>', 'comma-separated language list', {default: 'python,go,rust,csharp,java'})
    .option('--maven <command>', 'Maven executable', {default: process.platform === 'win32' ? 'mvn.cmd' : 'mvn'})
    .action(async (options: Options) => {
      try { await main(options); } catch (error) { console.error(error); process.exitCode = 1; }
    });
cli.help();
cli.parse();
