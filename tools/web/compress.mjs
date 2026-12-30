// node compress.mjs FILE...: writes FILE.br and FILE.gz beside each file, for the web
// server to send instead (Caddy's `precompressed`). Where that saves under 3% it writes neither.
import { readFile, writeFile } from 'node:fs/promises';
import { promisify } from 'node:util';
import zlib from 'node:zlib';

const brotli = promisify(zlib.brotliCompress);
const gzip = promisify(zlib.gzip);

await Promise.all(process.argv.slice(2).map(async (file) => {
  const bytes = await readFile(file);
  const small = await brotli(bytes, { params: { [zlib.constants.BROTLI_PARAM_SIZE_HINT]: bytes.length } });
  if (small.length < bytes.length * 0.97) {
    await writeFile(file + '.br', small);
    await writeFile(file + '.gz', await gzip(bytes, { level: 9 }));
  }
}));
