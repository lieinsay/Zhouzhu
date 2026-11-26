import { execFile } from 'node:child_process';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const run = promisify(execFile);
const catalogScript = fileURLToPath(new URL('../studio/catalog.py', import.meta.url));

export async function loadCatalog(repositoryRoot) {
  const python = process.platform === 'win32' ? 'python' : 'python3';
  try {
    const { stdout } = await run(python, ['-B', '-X', 'utf8', catalogScript, resolve(repositoryRoot)], {
      encoding: 'utf8',
      maxBuffer: Infinity,
      windowsHide: true,
    });
    return JSON.parse(stdout);
  } catch (error) {
    const detail = error.stderr?.trim() || '无法读取 Python 内容目录：' + error.message;
    throw new Error(detail, { cause: error });
  }
}
