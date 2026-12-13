// Draws the two comparison cards at the top of the READMEs from one benchmark
// archive: apps/docs/assets/hero.svg (English) and hero.zh.svg (Chinese).
//
//   pnpm docs:hero                                          # newest archive
//   pnpm docs:hero --archive apps/docs/benchmarks/v0.8.0/<run>
//   pnpm docs:hero --platform linux-x64
//
// The cards compare Cold Start latency (Shotium vs Playwright) and Memory Peak
// under soak testing (Shotium vs Chrome) from the trusted benchmark archive.
//
// Run it after `bench(results)` lands for a release, and commit the SVGs.

import {existsSync, readdirSync, readFileSync, writeFileSync} from 'node:fs';
import path from 'node:path';

import {cac} from 'cac';

import {assetsDir, repoRoot} from '../lib/docs-workspace.ts';
import {resolve} from '../lib/repo.ts';

export const ARCHIVES = path.join(repoRoot, 'apps', 'docs', 'benchmarks');

export interface Distribution {
  n: number;
  p50: number;
  max: number;
}

export interface Cell {
  engine: string;
  scenario: string;
  concurrency: number;
  status: string;
  ranking_eligible: boolean;
  shots: number | null;
  wall_time_ms: Distribution | null;
  peak_rss_bytes: Distribution | null;
}

export interface PlatformSummary {
  platform: string;
  status: string;
  shotium_version: string;
  packages: Record<string, string>;
  engines: {engine: string; status: string; binary_version: string | null}[];
  scenarios: Cell[];
}

export interface Figures {
  platform: string;
  shotium: string;
  cold: {
    ours_ms: number;
    theirs_ms: number;
    theirs_label: string;
    theirs_full: string;
    multiplier: string;
  };
  memory: {
    ours_bytes: number;
    theirs_bytes: number;
    theirs_label: string;
    theirs_full: string;
    multiplier: string;
  };
}

export function newestArchive(root = ARCHIVES): string {
  let best: {directory: string; generated: string} | null = null;
  for (const version of readdirSync(root, {withFileTypes: true})) {
    if (!version.isDirectory() || !version.name.startsWith('v')) continue;
    for (const run of readdirSync(path.join(root, version.name), {withFileTypes: true})) {
      const directory = path.join(root, version.name, run.name);
      const manifest = path.join(directory, 'manifest.json');
      if (!run.isDirectory() || !existsSync(manifest)) continue;
      const {generated_utc, publishable} = JSON.parse(readFileSync(manifest, 'utf8')) as {generated_utc: string; publishable: boolean};
      if (!publishable) continue;
      if (!best || generated_utc > best.generated) best = {directory, generated: generated_utc};
    }
  }
  if (!best) throw new Error(`no publishable archive under ${root}`);
  return best.directory;
}

export function readPlatform(archive: string, platform: string): PlatformSummary {
  const file = path.join(archive, platform, 'summary.json');
  if (!existsSync(file)) throw new Error(`${archive} has no ${platform}/summary.json`);
  return JSON.parse(readFileSync(file, 'utf8')) as PlatformSummary;
}

function verifyCell(summary: PlatformSummary, scenario: string, engine: string, concurrency: number): Cell {
  const cell = summary.scenarios.find((c) => c.scenario === scenario && c.engine === engine && c.concurrency === concurrency);
  if (!cell) throw new Error(`${summary.platform}: no ${scenario} cell for ${engine}`);
  if (cell.status !== 'pass' || !cell.ranking_eligible) {
    throw new Error(`${summary.platform}: the ${scenario} cell for ${engine} is ${cell.status}` +
      `${cell.ranking_eligible ? '' : ', not ranking-eligible'} (${cell.shots ?? 0} shots); refusing to draw it`);
  }
  return cell;
}

export function multiplier(theirs: number, ours: number): string {
  return `${(theirs / ours).toFixed(1)}×`;
}

export function bytes(value: number): string {
  return value >= 1e9 ? `${(value / 1e9).toFixed(1)} GB` : `${Math.round(value / 1e6)} MB`;
}

export function figures(summary: PlatformSummary): Figures {
  const coldOurs = verifyCell(summary, 'cold', 'shotium', 1);
  const coldTheirs = verifyCell(summary, 'cold', 'playwright-chrome', 1);
  if (!coldOurs.wall_time_ms?.p50 || !coldTheirs.wall_time_ms?.p50) {
    throw new Error(`${summary.platform}: missing cold start p50 timing`);
  }

  const soakOurs = verifyCell(summary, 'soak', 'shotium', 4);
  const soakTheirs = verifyCell(summary, 'soak', 'puppeteer-chrome', 4);
  if (!soakOurs.peak_rss_bytes?.max || !soakTheirs.peak_rss_bytes?.max) {
    throw new Error(`${summary.platform}: missing soak peak RSS memory`);
  }

  return {
    platform: summary.platform,
    shotium: summary.shotium_version,
    cold: {
      ours_ms: Math.round(coldOurs.wall_time_ms.p50),
      theirs_ms: Math.round(coldTheirs.wall_time_ms.p50),
      theirs_label: 'Playwright',
      theirs_full: 'Playwright + Chromium',
      multiplier: multiplier(coldTheirs.wall_time_ms.p50, coldOurs.wall_time_ms.p50),
    },
    memory: {
      ours_bytes: soakOurs.peak_rss_bytes.max,
      theirs_bytes: soakTheirs.peak_rss_bytes.max,
      theirs_label: 'Chrome',
      theirs_full: 'Puppeteer + Chrome',
      multiplier: multiplier(soakTheirs.peak_rss_bytes.max, soakOurs.peak_rss_bytes.max),
    },
  };
}

const FONT = "-apple-system, BlinkMacSystemFont, 'Segoe UI', 'Helvetica Neue', Arial, 'PingFang SC', 'Microsoft YaHei', sans-serif";

function escape(text: string): string {
  return text.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

// Keep the artwork self-contained for GitHub and offline viewers. Each
// moving group uses local coordinates so only the illustration moves.
const ARTWORK = `<defs>
  <radialGradient id="flare">
    <stop stop-color="#fff" stop-opacity=".85"/>
    <stop offset=".18" stop-color="#e7faff" stop-opacity=".3"/>
    <stop offset="1" stop-color="#fff" stop-opacity="0"/>
  </radialGradient>
  <g id="glint" fill="#fff">
    <circle r="15" fill="url(#flare)"/>
    <path d="M-14 0Q-.5 -.5 0 -9Q.5 -.5 14 0Q.5 .5 0 9Q-.5 .5 -14 0"/>
  </g>

  <linearGradient id="trail">
    <stop stop-color="#00d6ff" stop-opacity="0"/>
    <stop offset="1" stop-color="#82ffeb"/>
  </linearGradient>
  <linearGradient id="wing" x1="0" y1="1" x2=".8" y2="0">
    <stop stop-color="#0983ce"/>
    <stop offset=".42" stop-color="#05c6eb"/>
    <stop offset=".75" stop-color="#5fffea"/>
    <stop offset="1" stop-color="#ddfff4"/>
  </linearGradient>
  <linearGradient id="fold" x1="0" y1=".8" x2="1" y2=".18">
    <stop stop-color="#37fff3"/>
    <stop offset=".42" stop-color="#11cbc7"/>
    <stop offset=".8" stop-color="#04919e"/>
    <stop offset="1" stop-color="#51ffda"/>
  </linearGradient>
  <linearGradient id="rim">
    <stop stop-color="#00729d"/>
    <stop offset=".45" stop-color="#036fa8"/>
    <stop offset=".52" stop-color="#3bffcb"/>
    <stop offset=".57" stop-color="#0cb9ba"/>
    <stop offset="1" stop-color="#9dffeb"/>
  </linearGradient>
  <g id="chevron" stroke-linejoin="round" stroke-width=".8">
    <path d="M-28 -36L2 0 -28 36 -34 42 -4 6 -34 -30Z" fill="#04799e" stroke="#0391ba"/>
    <path d="M-28 36H-5Q-1 36 1 34L31 2 26 10 -4 40Q-6 42 -10 42H-34Z" fill="url(#rim)" stroke="#63fffa"/>
    <path d="M-28 -36H-5Q-1 -36 1 -34L31 -2Q33 0 31 2L1 34Q-1 36 -5 36H-28L2 0Z" fill="url(#wing)" stroke="#abfffa"/>
    <path d="M2 0H32L1 34Q-1 36 -5 36H-28Z" fill="url(#fold)"/>
    <path d="M-28 -36H-5Q-1 -36 1 -34L31 -2M2 0L-28 36H-5" fill="none" stroke="#eaffff" stroke-width="1.2"/>
    <path d="M-13 -34H-4L28 -1H23Z" fill="#fff" opacity=".2"/>
    <path d="M-23 34L4 2H9L-20 34Z" fill="#fff" opacity=".24"/>
  </g>
  <g id="velocity" transform="translate(312 65) scale(.92) rotate(-13) skewX(-9)">
    <g class="trails" stroke="url(#trail)" stroke-linecap="round">
      <path d="M-135 -29H-50M-92 -19H2M-141 -6H-38M-111 8H-25M-81 29H-6M-83 37H-27" opacity=".4"/>
      <path d="M-107 -27H-42M-112 -4H-52M-74 14H-33M-76 29H-51" stroke-width="2.5" opacity=".55"/>
      <path d="M-92 -9H-69M-94 12H-64M-91 34H-80M-79 -43H-60M-7 -43H12"/>
    </g>
    <use class="chevron" xlink:href="#chevron" x="-37" opacity=".42"/>
    <g class="chevron middle">
      <use xlink:href="#chevron" opacity=".7"/>
      <use xlink:href="#glint" transform="translate(-28 36) scale(.5)"/>
    </g>
    <g class="chevron front">
      <use xlink:href="#chevron" x="37"/>
      <use xlink:href="#glint" transform="translate(29 -36) scale(.74)"/>
    </g>
  </g>

  <linearGradient id="glass" x1=".15" y1=".9" x2=".9" y2=".05">
    <stop stop-color="#4f33e3"/>
    <stop offset=".45" stop-color="#9772ff"/>
    <stop offset=".78" stop-color="#d7adff"/>
    <stop offset="1" stop-color="#f2dcff"/>
  </linearGradient>
  <linearGradient id="edge">
    <stop stop-color="#d3bbff"/>
    <stop offset=".07" stop-color="#8868ff"/>
    <stop offset=".43" stop-color="#331890"/>
    <stop offset=".5" stop-color="#b990ff"/>
    <stop offset=".56" stop-color="#803af9"/>
    <stop offset=".96" stop-color="#c076ff"/>
    <stop offset="1" stop-color="#f9cdff"/>
  </linearGradient>
  <g id="slab" stroke-linejoin="round">
    <path d="M-62 0V8Q-62 11 -57 13L-7 38Q0 41.5 7 38L57 13Q62 11 62 8V0Z" fill="url(#edge)" stroke="#be95ff"/>
    <path d="M-57 -5L-7 -30Q0 -33.5 7 -30L57 -5Q67 0 57 5L7 30Q0 33.5 -7 30L-57 5Q-67 0 -57 -5Z" fill="url(#glass)" stroke="#f1deff" stroke-width="1.3"/>
    <path d="M-57 5L-7 30Q0 33.5 7 30L57 5M-50 13L-25 25.5" fill="none" stroke="#fff" stroke-opacity=".8"/>
    <path d="M-42 -12L-25 -21 23 22 9 29Z" fill="#fff" opacity=".16"/>
    <path d="M-21 -23L-18 -24.5 29 19 26 20.5Z" fill="#fff" opacity=".1"/>
    <path d="M7 35L56 10M-8 35L-54 12" fill="none" stroke="#eba7ff" stroke-opacity=".65"/>
  </g>
  <g id="layers" transform="translate(313 66) scale(.93)">
    <g fill="none" stroke="#b481ff" stroke-width=".8">
      <path d="M-100 -31L-36 1M-96 29L-38 0M-60 53L50 -2 110 28M47 -5L101 -32M-36 -53L72 1M41 53L-55 5" opacity=".32"/>
      <path d="M-103 16L-38 -16M88 48L45 26M42 -19L108 -52M-66 -44L-33 -28" opacity=".55" stroke-dasharray="3 5"/>
    </g>
    <use xlink:href="#slab" y="22" opacity=".5"/>
    <g class="middle-plate">
      <use xlink:href="#slab" opacity=".79"/>
      <use xlink:href="#glint" transform="translate(-42 17) scale(.57)"/>
    </g>
    <g class="upper">
      <use xlink:href="#slab" y="-22"/>
      <g transform="translate(0 -22) scale(1 .5) rotate(45)" fill="none" stroke="#fff" stroke-width="2.4">
        <rect x="-17" y="-17" width="34" height="34" rx="4"/>
        <rect x="-9" y="-9" width="18" height="18" rx="2.5" fill="#fff" stroke="none" opacity=".88"/>
        <path id="pins" d="M-10 -18V-25 M0 -18V-25 M10 -18V-25 M-10 18V25 M0 18V25 M10 18V25" stroke-linecap="round"/>
        <use xlink:href="#pins" transform="rotate(90)"/>
      </g>
      <use xlink:href="#glint" transform="translate(43 -34) scale(.78)"/>
    </g>
  </g>
</defs>`;

interface Metric {
  id: 'velocity' | 'layers';
  label: string;
  multiplier: string;
  ours: string;
  theirs: string;
  engine: string;
  ratio: number;
  color: string;
  light: string;
}

function panel(m: Metric, x: number, zh: boolean): string {
  const {id, color, light} = m;
  // Reserve the same space for the multiplier on platforms with different fonts.
  const numberWidth = m.multiplier.length <= 4 ? 117 : 145;
  // A lower time corresponds to higher speed, whereas RSS is plotted directly.
  const up = id === 'velocity' ? m.ratio < 1 : m.ratio > 1;
  const indicator = m.multiplier === '1.0×' ? 'M-6 0H6' : 'M-5.5 -5.5L5.5 5.5M-5 5.5H5.5V-5';
  const track = 164;
  const row = (y: number, label: string, value: string, primary: boolean): string => {
    const width = (track * Math.min(1, primary ? m.ratio : 1 / m.ratio)).toFixed(2);
    return `<g class="row" transform="translate(24 ${y})">
      <circle cx="5" r="4.25" fill="${primary ? color : 'none'}" stroke="${primary ? color : '#8996ae'}" stroke-width="1.5"/>
      <text x="19" y="5" font-size="15.5" font-weight="${primary ? 600 : 500}" fill="${primary ? '#f9fbff' : '#b5bfd1'}">${escape(label)}</text>
      <g class="meter">
        <rect x="111" y="-4" width="${track}" height="8" rx="4" fill="#202939"/>
        <rect x="111" y="-4" width="${width}" height="8" rx="4" fill="${primary ? color : '#66728e'}"/>${primary ? '' : `
        <rect x="111" y="-4" width="${width}" height="8" rx="4" fill="url(#ticks)"/>`}
      </g>
      <text x="354" y="5" text-anchor="end" font-size="16" font-weight="${primary ? 700 : 500}" fill="${primary ? color : '#c5cedd'}">${escape(value)}</text>
    </g>`;
  };
  return `<g transform="translate(${x} 0)">
    <defs>
      <radialGradient id="${id}-glow" cx=".77" cy=".26" r=".53">
        <stop stop-color="${light}" stop-opacity=".61"/>
        <stop offset=".5" stop-color="${light}" stop-opacity=".19"/>
        <stop offset="1" stop-color="${light}" stop-opacity="0"/>
      </radialGradient>
      <linearGradient id="${id}-number" x1="0" y1="0" x2="1" y2=".4">
        <stop stop-color="#fff"/>
        <stop offset="1" stop-color="${color}"/>
      </linearGradient>
      <linearGradient id="${id}-border" x1=".1" y1="1" x2=".9" y2="0">
        <stop stop-color="#263044"/>
        <stop offset=".68" stop-color="#303952"/>
        <stop offset="1" stop-color="${color}" stop-opacity=".67"/>
      </linearGradient>
    </defs>
    <g clip-path="url(#panel)">
      <rect width="402" height="226" fill="#0b101c"/>
      <rect width="402" height="226" fill="url(#${id}-glow)"/>
      <rect x="209" width="193" height="127" fill="url(#dots)"/>
      <use xlink:href="#${id}"/>
      <path d="M24 39L29 26H33L28 39Z M32 39L37 26H41L36 39Z" fill="${color}"/>
      <text class="title" x="50" y="39" font-size="${zh ? 17 : 15}" font-weight="700" letter-spacing="1.3" fill="#f4f6ff">${escape(m.label.toUpperCase())}</text>
      <text x="22" y="108" font-size="60" font-weight="700" letter-spacing="-2.6" textLength="${numberWidth}" lengthAdjust="spacingAndGlyphs" fill="url(#${id}-number)">${escape(m.multiplier)}</text>
      <g transform="translate(${numberWidth + 49} 88) scale(1 ${up ? -1 : 1})" stroke="${color}" stroke-width="2" fill="none" stroke-linecap="round" stroke-linejoin="round">
        <circle r="15.5" fill="${color}" fill-opacity=".1" stroke-width="1" stroke-opacity=".33"/>
        <path d="${indicator}"/>
      </g>
      <path d="M24 133.5H378" stroke="#fff" stroke-opacity=".13"/>
      ${row(163, 'Shotium', m.ours, true)}
      ${row(196, m.engine, m.theirs, false)}
    </g>
    <rect x=".5" y=".5" width="401" height="225" rx="20" fill="none" stroke="url(#${id}-border)"/>
  </g>`;
}

export function render(f: Figures, locale: 'en' | 'zh'): string {
  const zh = locale === 'zh';
  const {cold, memory} = f;
  const speed: Metric = {
    id: 'velocity', label: zh ? '冷启动速度' : 'Cold start speed',
    multiplier: cold.multiplier, ours: `${cold.ours_ms} ms`, theirs: `${cold.theirs_ms} ms`,
    engine: cold.theirs_label, ratio: cold.ours_ms / cold.theirs_ms, color: '#57f6da', light: '#00899a',
  };
  const peak: Metric = {
    id: 'layers', label: zh ? '内存峰值' : 'Peak memory',
    multiplier: memory.multiplier, ours: bytes(memory.ours_bytes), theirs: bytes(memory.theirs_bytes),
    engine: memory.theirs_label, ratio: memory.ours_bytes / memory.theirs_bytes, color: '#cfabff', light: '#7735d9',
  };
  const title = `shotium ${f.shotium} vs ${cold.theirs_full} & ${memory.theirs_full}`;
  const coldValues = `Shotium ${speed.ours} / ${speed.engine} ${speed.theirs}`;
  const peakValues = `Shotium ${peak.ours} / ${peak.engine} ${peak.theirs}`;
  const description = zh
    ? `冷启动延迟 P50（${speed.multiplier}）为 ${coldValues}。内存峰值（${peak.multiplier}）为 ${peakValues}。条形较短表示启动更快或更省内存。`
    : `Cold start P50 (${speed.multiplier}) compares ${coldValues}. Memory peak (${peak.multiplier}) compares ${peakValues}. Shorter bars indicate faster starts or less memory.`;
  const measured = zh ? '实测版本' : 'Tested on';
  const caption = zh ? '冷启动 P50　·　并发 4，连续截图 1,000 张' : 'Cold start P50　·　1,000 shots at concurrency 4';
  return `<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="820" height="258" viewBox="0 0 820 258" role="img" aria-labelledby="title" aria-describedby="desc" font-family="${FONT}">
<title id="title">${escape(title)}</title>
<desc id="desc">${escape(description)}</desc>
<style>
  .caption { fill: #5c6a80; }
  @media (prefers-color-scheme: dark) {
    .caption { fill: #97a6bb; }
  }
  @media (max-width: 600px) {
    .title { font-size: 19px; letter-spacing: .7px; }
    .row text { font-size: 22px; transform: translateY(2.5px); }
    .meter { transform: translateX(91px) scaleX(.57); }
    .caption { font-size: 18px; }
    .runner { display: none; }
  }
  @media (prefers-reduced-motion: no-preference) {
    .chevron { animation: dash 4.4s ease-in-out infinite; }
    .middle { animation-delay: .15s; }
    .front { animation-delay: .3s; }
    .trails { animation: rush 4.4s ease-in-out infinite; }
    .upper { animation: lift 4.4s ease-in-out infinite; }
    .middle-plate { animation: float 4.4s ease-in-out infinite; }
    @keyframes dash {
      15% { transform: translateX(-3px); }
      29% { transform: translateX(5px); }
      52%, 100% { transform: translateX(0); }
    }
    @keyframes rush {
      28% { transform: translateX(-16px); opacity: .45; }
      52%, 100% { transform: translateX(0); }
    }
    @keyframes lift { 50% { transform: translateY(-6px); } }
    @keyframes float { 50% { transform: translateY(-3px); } }
  }
</style>
${ARTWORK}
<defs>
  <clipPath id="panel"><rect width="402" height="226" rx="20"/></clipPath>
  <pattern id="dots" width="14" height="14" patternUnits="userSpaceOnUse">
    <circle cx="4" cy="5" r=".75" fill="#b6d4f3" opacity=".18"/>
  </pattern>
  <pattern id="ticks" width="5" height="8" patternTransform="skewX(-25)" patternUnits="userSpaceOnUse">
    <rect width="1.6" height="8" fill="#080c10" opacity=".52"/>
  </pattern>
</defs>
${panel(speed, 0, zh)}
${panel(peak, 418, zh)}
<text class="caption" x="410" y="249" text-anchor="middle" font-size="12.5">${measured} v${escape(f.shotium)}　·　<tspan class="runner">GitHub Actions　·　</tspan>${escape(f.platform)}　·　${caption}</text>
</svg>`;
}

if (process.argv[1] && path.resolve(process.argv[1]) === import.meta.filename) {
  const cli = cac('pnpm docs:hero');
  cli.command('', 'draw the README comparison cards from a benchmark archive')
    .option('--archive <dir>', 'archive directory, relative to the repository root; the newest publishable one under apps/docs/benchmarks by default')
    .option('--platform <id>', 'platform whose cells are drawn', {default: 'linux-x64'})
    .action((options: {archive?: string; platform: string}) => {
      const archive = options.archive ? resolve(options.archive) : newestArchive();
      const summary = readPlatform(archive, options.platform);
      const f = figures(summary);
      for (const [locale, file] of [['en', 'hero.svg'], ['zh', 'hero.zh.svg']] as const) {
        const target = path.join(assetsDir, file);
        writeFileSync(target, render(f, locale));
        console.log(`wrote ${path.relative(repoRoot, target)}`);
      }
      console.log(`${path.relative(repoRoot, archive)} · ${f.platform} · shotium ${f.shotium}`);
      console.log(`  cold start: ${f.cold.ours_ms} ms vs ${f.cold.theirs_ms} ms (${f.cold.multiplier})`);
      console.log(`  memory peak: ${bytes(f.memory.ours_bytes)} vs ${bytes(f.memory.theirs_bytes)} (${f.memory.multiplier})`);
    });
  cli.help();
  cli.parse();
}
