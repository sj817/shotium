import {pathToFileURL} from 'node:url';
import {resolve} from './repo.ts';

export function heifFixtureHtml(): string {
  const original = pathToFileURL(resolve('shot/testdata/heif-smoke.heic')).href;
  const sequence = pathToFileURL(resolve('shot/testdata/heif-sequence-smoke.heif')).href;
  return `<!doctype html><style>body{margin:0;display:flex}img{display:block}</style><img src="${original}"><img src="${sequence}">`;
}
