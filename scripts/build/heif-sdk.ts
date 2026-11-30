// Build the Windows x64 HEIF SDK with the same compiler and SDK as Shotium.
import {createHash} from 'node:crypto';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import path from 'node:path';
import {execa} from 'execa';
import {resolve} from '../lib/repo.ts';

const sources = [
  {name: 'libde265', version: '1.1.3', sha256: '189baa08fd6d2dd34db099de411bd6b2e6bd5eb88e81236a3d0fa3826b9715c4'},
  {name: 'libheif', version: '1.23.7', sha256: '90e389caad285ca4946461d56d1c115e56bcbb5141d9038050282af91064fbc7'},
] as const;

const sdk = resolve('out/heif-sdk');
const prefix = path.join(sdk, 'install');
const llvm = resolve('third_party/llvm-build/Release+Asserts/bin');

function digest(bytes: Buffer): string {
  return createHash('sha256').update(bytes).digest('hex');
}

async function extractSource(source: typeof sources[number]): Promise<string> {
  const name = source.name + '-' + source.version;
  const archive = path.join(sdk, name + '.tar.gz');
  const url = 'https://codeload.github.com/strukturag/' + source.name + '/tar.gz/refs/tags/v' + source.version;
  let bytes = await readFile(archive).catch(() => Buffer.alloc(0));
  if (digest(bytes) !== source.sha256) {
    const result = await fetch(url, {signal: AbortSignal.timeout(120_000)});
    if (!result.ok) throw new Error(name + ': download failed with HTTP ' + result.status);
    bytes = Buffer.from(await result.arrayBuffer());
    if (digest(bytes) !== source.sha256) throw new Error(name + ': source checksum mismatch');
    await writeFile(archive, bytes);
  }
  await execa('tar', ['-xzf', archive, '-C', sdk], {stdio: 'inherit'});
  return path.join(sdk, name);
}

async function main(): Promise<void> {
  if (process.platform !== 'win32' || process.arch !== 'x64') {
    throw new Error('the HEIF SDK build requires Windows x64');
  }
  await mkdir(sdk, {recursive: true});
  const environment: NodeJS.ProcessEnv = {};
  const vars = await readFile(resolve('out/Shot/environment.x64'), 'utf8');
  for (const entry of vars.split('\0')) {
    const equal = entry.indexOf('=');
    const key = entry.slice(0, equal).toUpperCase();
    if (['PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'SYSTEMROOT'].includes(key)) {
      environment[key] = entry.slice(equal + 1);
    }
  }
  if (!environment.PATH || !environment.INCLUDE || !environment.LIB) {
    throw new Error('out/Shot/environment.x64 is missing the C++ toolchain environment');
  }
  // Depot Tools also puts an extensionless shell wrapper named ninja on PATH.
  // CMake needs a Windows executable it can invoke directly.
  const {stdout} = await execa('where.exe', ['ninja.exe'], {env: environment});
  const ninja = stdout.split(/\r?\n/)[0]!.trim();

  const [de265, heif] = await Promise.all(sources.map(extractSource));
  const cmake = (args: string[]) => execa('cmake', args, {env: environment, stdio: 'inherit'});

  async function build(name: string, source: string, options: string[]): Promise<void> {
    const output = path.join(sdk, name);
    await cmake([
      '-S', source, '-B', output, '-G', 'Ninja', '-DCMAKE_MAKE_PROGRAM=' + ninja,
      '-DCMAKE_C_COMPILER=' + path.join(llvm, 'clang-cl.exe'),
      '-DCMAKE_CXX_COMPILER=' + path.join(llvm, 'clang-cl.exe'),
      '-DCMAKE_LINKER=' + path.join(llvm, 'lld-link.exe'),
      '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=' + prefix,
      '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded',
      '-DBUILD_SHARED_LIBS=ON', ...options,
    ]);
    await cmake(['--build', output, '--parallel', '4']);
    await cmake(['--install', output]);
  }

  await build('de265', de265, [
    '-DENABLE_DECODER=OFF', '-DENABLE_SDL=OFF', '-DENABLE_SIMD=OFF',
  ]);
  await build('heif', heif, [
    '-DCMAKE_PREFIX_PATH=' + prefix, '-DWITH_LIBDE265=ON', '-DWITH_X265=OFF',
    '-DWITH_X264=OFF', '-DWITH_OPENH264_DECODER=OFF', '-DWITH_AOM_ENCODER=OFF',
    '-DWITH_AOM_DECODER=OFF', '-DWITH_LIBSHARPYUV=OFF', '-DWITH_EXAMPLES=OFF',
    '-DWITH_GDK_PIXBUF=OFF', '-DBUILD_TESTING=OFF', '-DBUILD_DOCUMENTATION=OFF',
    '-DENABLE_PLUGIN_LOADING=OFF', '-DENABLE_PARALLEL_TILE_DECODING=OFF',
  ]);

  const [de265License, heifLicense] = await Promise.all([de265, heif].map(source => readFile(path.join(source, 'COPYING'), 'utf8')));
  const notice = [
    'Shotium HEIF decoding uses libde265 and libheif under the GNU Lesser General Public License.',
    'Copyright and license notices are reproduced below. The corresponding source is available at these pinned URLs.',
    ...sources.map(source => source.name + ' ' + source.version +
        ': https://codeload.github.com/strukturag/' + source.name + '/tar.gz/refs/tags/v' + source.version +
        '\nSHA-256: ' + source.sha256),
    'Build instructions and options are in scripts/build/heif-sdk.ts in the Shotium source release.',
    'You may replace the two DLLs beside the engine with ABI-compatible builds of the libraries.',
    '--- libde265 COPYING ---\n' + de265License,
    '--- libheif COPYING ---\n' + heifLicense,
  ];
  await writeFile(path.join(prefix, 'bin', 'HEIF-NOTICES.txt'), notice.join('\n\n'), 'utf8');
}

await main();
