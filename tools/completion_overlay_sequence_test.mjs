#!/usr/bin/env node
/**
 * Pure regression tests for mini-game completion overlay sequencing.
 *
 * Bundles `client/src/minigames/completion_overlay_sequence.ts` with the
 * client's esbuild and asserts that Land Patent, King's Message unlock, and
 * results overlays are ordered correctly for every completion combination.
 *
 * Run from the repository root:
 *
 *   node tools/completion_overlay_sequence_test.mjs
 */

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const esbuild = path.join(repo_root, 'client', 'node_modules', '.bin', 'esbuild');
const source = path.join(
  repo_root,
  'client',
  'src',
  'minigames',
  'completion_overlay_sequence.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`completion_overlay_sequence.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'completion-overlays-'));
const bundle_path = path.join(work_dir, 'completion_overlay_sequence.mjs');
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

  const { plan_completion_overlays } = await import(pathToFileURL(bundle_path).href);

  assert.deepEqual(
    plan_completion_overlays({ land_patent_earned: true, unlock_count: 0 }),
    ['land_patent', 'results']
  );
  assert.deepEqual(
    plan_completion_overlays({ land_patent_earned: true, unlock_count: 1 }),
    ['land_patent', 'unlock', 'results']
  );
  assert.deepEqual(
    plan_completion_overlays({ land_patent_earned: false, unlock_count: 2 }),
    ['unlock', 'results']
  );
  assert.deepEqual(
    plan_completion_overlays({ land_patent_earned: false, unlock_count: 0 }),
    ['results']
  );
  assert.deepEqual(
    plan_completion_overlays({ land_patent_earned: true, unlock_count: 3 }),
    ['land_patent', 'unlock', 'results']
  );

  // Repeated calls remain deterministic and return independent arrays.
  const first = plan_completion_overlays({ land_patent_earned: true, unlock_count: 1 });
  const second = plan_completion_overlays({ land_patent_earned: true, unlock_count: 1 });
  assert.deepEqual(first, second);
  assert.notEqual(first, second);

  console.log('completion_overlay_sequence_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
