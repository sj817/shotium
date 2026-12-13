import {createRequire} from 'node:module';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

// Every emitted chunk lives in dist/. The .node loader and package
// resolution must both start here, even when the caller runs elsewhere.
export const moduleDirectory = path.dirname(fileURLToPath(import.meta.url));

export const nodeRequire = createRequire(import.meta.url);

// Importing the library need not load crypto, networking or process creation.
// Cache identities and daemon endpoints still use the same bytes and digests.
export function hexDigest(algorithm: 'sha1'|'sha256', value: string): string {
  const {createHash} = nodeRequire('node:crypto') as typeof import('node:crypto');
  return createHash(algorithm).update(value).digest('hex');
}
