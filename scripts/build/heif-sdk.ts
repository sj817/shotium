// Build the pinned shared HEIF libraries for the engine's target platform.
import {createHash} from 'node:crypto';
import {copyFile, mkdir, readFile, writeFile} from 'node:fs/promises';
import path from 'node:path';
import {parseArgs} from 'node:util';
import {execa} from 'execa';
import {heifRuntimeFiles, type NativeOS} from '../lib/release-artifacts.ts';
import {resolve} from '../lib/repo.ts';

const sources = [
  {name: 'libde265', version: '1.1.3', sha256: '189baa08fd6d2dd34db099de411bd6b2e6bd5eb88e81236a3d0fa3826b9715c4'},
  {name: 'libheif', version: '1.23.7', sha256: '90e389caad285ca4946461d56d1c115e56bcbb5141d9038050282af91064fbc7'},
] as const;

const {values} = parseArgs({options: {
  cpu: {type: 'string', default: process.arch},
  'linux-libc': {type: 'string'},
  out: {type: 'string', default: 'out/heif-sdk'},
}});
const {cpu, 'linux-libc': linuxLibc} = values;
const sdk = resolve(values.out);
const hostPlatforms: Partial<Record<NodeJS.Platform, NativeOS>> = {win32: 'win', darwin: 'mac', linux: 'linux'};
const os = hostPlatforms[process.platform];
if (!os || (cpu !== 'x64' && cpu !== 'arm64')) throw new Error('HEIF SDK requires Windows, macOS or Linux and an x64 or arm64 target');
if (linuxLibc && (os !== 'linux' || !['glibc', 'musl'].includes(linuxLibc))) {
  throw new Error('--linux-libc expects glibc or musl on a Linux host');
}
if (os !== 'win' && cpu !== process.arch) throw new Error('the HEIF SDK build must run on the target CPU');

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
  return name;
}

async function windowsToolchain(): Promise<{env: NodeJS.ProcessEnv; options: string[]}> {
  const env: NodeJS.ProcessEnv = {};
  const environmentFile = `out/Shot/environment.${cpu}`;
  const vars = await readFile(resolve(environmentFile), 'utf8');
  for (const entry of vars.split('\0')) {
    const equal = entry.indexOf('=');
    const key = entry.slice(0, equal).toUpperCase();
    if (['PATH', 'INCLUDE', 'LIB', 'LIBPATH', 'SYSTEMROOT'].includes(key)) env[key] = entry.slice(equal + 1);
  }
  if (!env.PATH || !env.INCLUDE || !env.LIB) {
    throw new Error(environmentFile + ' is missing the C++ toolchain environment');
  }
  // Depot Tools also puts an extensionless shell wrapper named ninja on PATH.
  const {stdout} = await execa('where.exe', ['ninja.exe'], {env});
  const llvm = resolve('third_party/llvm-build/Release+Asserts/bin');
  const target = (cpu === 'arm64' ? 'aarch64' : 'x86_64') + '-pc-windows-msvc';
  return {env, options: [
    '-DCMAKE_MAKE_PROGRAM=' + stdout.split(/\r?\n/)[0]!.trim(),
    '-DCMAKE_C_COMPILER=' + path.join(llvm, 'clang-cl.exe'),
    '-DCMAKE_CXX_COMPILER=' + path.join(llvm, 'clang-cl.exe'),
    '-DCMAKE_LINKER=' + path.join(llvm, 'lld-link.exe'),
    '-DCMAKE_C_COMPILER_TARGET=' + target, '-DCMAKE_CXX_COMPILER_TARGET=' + target,
    '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded',
  ]};
}

async function main(os: NativeOS): Promise<void> {
  await mkdir(sdk, {recursive: true});
  const [de265, heif] = await Promise.all(sources.map(extractSource));
  const toolchain = os === 'win' ? await windowsToolchain() : undefined;
  const platformOptions = toolchain?.options ?? (os === 'mac' ? [
    '-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0', '-DCMAKE_INSTALL_NAME_DIR=@loader_path',
  ] : [
    '-DCMAKE_INSTALL_RPATH=$ORIGIN',
    '-DCMAKE_SHARED_LINKER_FLAGS=-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL',
  ]);
  const prefix = path.join(sdk, 'install');
  // The build directories are tied to the compiler and ABI. The install
  // prefix is what the corresponding GN graph consumes.
  const target = `${os}-${cpu}${linuxLibc ? `-${linuxLibc}` : ''}`;
  const work = linuxLibc ? '/sdk' : sdk;
  const install = path.join(work, 'install');
  function build(name: string, source: string, options: string[]): string[][] {
    const output = path.join(work, `${name}-${target}`);
    return [
      ['-S', path.join(work, source), '-B', output, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=' + install, '-DCMAKE_INSTALL_LIBDIR=lib',
        '-DBUILD_SHARED_LIBS=ON', ...platformOptions, ...options],
      ['--build', output, '--parallel', '4'],
      ['--install', output],
    ];
  }
  const de265Options = ['-DENABLE_DECODER=OFF', '-DENABLE_SDL=OFF'];
  if (os === 'win' && cpu === 'x64') {
    // libde265 checks CPUID before installing the SSE4.1 kernels. clang-cl
    // needs the ISA flag on their object target, never on the dispatcher.
    const include = path.join(work, 'de265-x86.cmake');
    await writeFile(include, [
      'if(CMAKE_VERSION VERSION_LESS 3.19)',
      '  set(ENABLE_SIMD OFF CACHE BOOL "" FORCE)',
      'else()',
      '  cmake_language(DEFER CALL target_compile_options x86_sse PRIVATE /clang:-msse4.1)',
      'endif()',
      '',
    ].join('\n'));
    de265Options.push('-DENABLE_SIMD=ON', '-DCMAKE_PROJECT_libde265_INCLUDE:FILEPATH=' + include,
      '-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /Gy /Gw /DNDEBUG');
  } else {
    de265Options.push('-DENABLE_SIMD=OFF');
  }
  const commands = [
    ...build('de265', de265, de265Options),
    ...build('heif', heif, [
      // Prefer size for the container parser. The pixel decoder stays at /O2.
      ...(os === 'win' ? ['-DCMAKE_CXX_FLAGS_RELEASE=/clang:-Oz /Gy /Gw /DNDEBUG'] : []),
      '-DCMAKE_PREFIX_PATH=' + install, '-DWITH_LIBDE265=ON', '-DWITH_X265=OFF',
      '-DWITH_X264=OFF', '-DWITH_OpenH264_DECODER=OFF', '-DWITH_AOM_ENCODER=OFF',
      '-DWITH_AOM_DECODER=OFF', '-DWITH_LIBSHARPYUV=OFF', '-DWITH_EXAMPLES=OFF',
      '-DWITH_GDK_PIXBUF=OFF', '-DBUILD_TESTING=OFF', '-DBUILD_DOCUMENTATION=OFF',
      '-DENABLE_PLUGIN_LOADING=OFF', '-DENABLE_PARALLEL_TILE_DECODING=OFF',
    ]),
  ];
  if (linuxLibc) {
    // Match Chromium's oldest glibc sysroot and the Alpine musl runtime used
    // by delivery CI. Each codec SDK is built on its native runner.
    const image = linuxLibc === 'glibc' ? 'ubuntu:20.04' : 'alpine:3.22';
    const packages = linuxLibc === 'glibc' ?
        'apt-get update -qq && apt-get install -y --no-install-recommends cmake g++-10 ninja-build && export CC=gcc-10 CXX=g++-10' :
        'apk add --no-cache cmake g++ ninja';
    const quote = (arg: string) => "'" + arg.replaceAll("'", "'\"'\"'") + "'";
    const script = [
      `trap 'chown -R ${process.getuid!()}:${process.getgid!()} /sdk' EXIT`,
      packages,
      ...commands.map(args => 'cmake ' + args.map(quote).join(' ')),
    ].join('\n');
    await execa('docker', ['run', '--rm', '--platform', `linux/${cpu === 'x64' ? 'amd64' : cpu}`,
      '--volume', `${sdk}:/sdk`, image, 'sh', '-ec', script], {stdio: 'inherit'});
  } else {
    for (const args of commands) await execa('cmake', args, {env: toolchain?.env, stdio: 'inherit'});
  }

  // GN and the archive writers need regular files, including on hosts where
  // CMake installs the SONAME or install-name path as a versioned symlink.
  const runtime = path.join(prefix, os === 'win' ? 'bin' : 'runtime');
  await mkdir(runtime, {recursive: true});
  if (os !== 'win') {
    for (const file of heifRuntimeFiles[os].filter(file => file !== 'HEIF-NOTICES.txt')) {
      await copyFile(path.join(prefix, 'lib', file), path.join(runtime, file));
    }
  }
  const [de265License, heifLicense] = await Promise.all([de265, heif].map(source => readFile(path.join(sdk, source, 'COPYING'), 'utf8')));
  const notice = [
    'Shotium HEIF decoding uses libde265 and libheif under the GNU Lesser General Public License.',
    'Copyright and license notices are reproduced below. The corresponding source is available at these pinned URLs.',
    ...sources.map(source => source.name + ' ' + source.version +
        ': https://codeload.github.com/strukturag/' + source.name + '/tar.gz/refs/tags/v' + source.version +
        '\nSHA-256: ' + source.sha256),
    'Build instructions and options are in scripts/build/heif-sdk.ts in the Shotium source release.',
    'You may replace the two shared libraries beside the engine with ABI-compatible builds.',
    '--- libde265 COPYING ---\n' + de265License,
    '--- libheif COPYING ---\n' + heifLicense,
  ];
  await writeFile(path.join(runtime, 'HEIF-NOTICES.txt'), notice.join('\n\n'), 'utf8');
}

await main(os);
