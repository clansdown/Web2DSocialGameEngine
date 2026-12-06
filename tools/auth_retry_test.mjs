#!/usr/bin/env node
/**
 * Pure regression tests for authenticated-request classification.
 *
 * Bundles `client/src/lib/auth_retry.ts` with the client's esbuild and asserts
 * that empty/non-JSON 401s, auth flags, and token errors are all refreshable
 * while ordinary domain errors are not.
 *
 * Run from the repository root:
 *
 *   node tools/auth_retry_test.mjs
 */

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const esbuild = path.join(repo_root, 'client', 'node_modules', '.bin', 'esbuild');
const source = path.join(repo_root, 'client', 'src', 'lib', 'auth_retry.ts');

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`auth_retry.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'auth-retry-'));
const bundle_path = path.join(work_dir, 'auth_retry.mjs');
try {
  const result = spawnSync(
    esbuild,
    [source, '--bundle', '--format=esm', '--platform=node', `--outfile=${bundle_path}`],
    { encoding: 'utf8' }
  );
  if (result.status !== 0) {
    console.error(result.stderr || result.stdout);
    process.exit(2);
  }

  const { is_auth_rejection } = await import(pathToFileURL(bundle_path).href);

  assert.equal(is_auth_rejection({}), false);
  assert.equal(is_auth_rejection({ http_status: 200 }), false);
  assert.equal(is_auth_rejection({ error: 'insufficient_gold' }), false);
  assert.equal(is_auth_rejection({ http_status: 401 }), true);
  assert.equal(
    is_auth_rejection({ http_status: 401, error: 'Server returned 401 with invalid response' }),
    true
  );
  assert.equal(is_auth_rejection({ needs_auth: true }), true);
  assert.equal(is_auth_rejection({ auth_failed: true }), true);
  for (const error of [
    'token_expired',
    'token_invalid',
    'token_missing',
    'unauthorized',
    'not_authenticated'
  ]) {
    assert.equal(is_auth_rejection({ error }), true, error);
  }

  console.log('auth_retry_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
