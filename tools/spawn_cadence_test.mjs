#!/usr/bin/env node
/**
 * Pure regression tests for Tower Defense per-spawn interval sampling.
 *
 * Bundles `client/src/minigames/tower_defense/spawn_cadence.ts` with the
 * client's esbuild and asserts range resolution, fallbacks, inclusive sampling,
 * independent draws, and degenerate ranges. Run from the repository root:
 *
 *   node tools/spawn_cadence_test.mjs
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
  'tower_defense',
  'spawn_cadence.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`spawn_cadence.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'spawn-cadence-'));
const bundle_path = path.join(work_dir, 'spawn_cadence.mjs');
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

  const { resolve_spawn_interval_range, sample_spawn_interval_ms } = await import(
    pathToFileURL(bundle_path).href
  );

  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms: 700, interval_ms_min: 650, interval_ms_max: 750 }),
    { min_ms: 650, max_ms: 750 }
  );
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms: 700 }),
    { min_ms: 700, max_ms: 700 }
  );
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms_max: 750, interval_ms_min: 650 }),
    { min_ms: 650, max_ms: 750 }
  );
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms_min: 900, interval_ms_max: 700 }),
    { min_ms: 700, max_ms: 900 }
  );
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms: 700, interval_ms_min: 650 }),
    { min_ms: 700, max_ms: 700 }
  );
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms: 700, interval_ms_min: Number.NaN, interval_ms_max: 750 }),
    { min_ms: 700, max_ms: 700 }
  );
  assert.deepEqual(resolve_spawn_interval_range({}), { min_ms: 1000, max_ms: 1000 });
  assert.deepEqual(
    resolve_spawn_interval_range({ interval_ms: -10 }),
    { min_ms: 1000, max_ms: 1000 }
  );

  const range = { min_ms: 650, max_ms: 750 };
  assert.equal(sample_spawn_interval_ms(range, () => 0), 650);
  assert.equal(sample_spawn_interval_ms(range, () => 0.999999), 750);
  assert.equal(sample_spawn_interval_ms(range, () => 1), 750);
  assert.equal(sample_spawn_interval_ms(range, () => Number.NaN), 650);
  assert.equal(sample_spawn_interval_ms({ min_ms: 800, max_ms: 800 }, () => 0.5), 800);

  const rolls = [0.1, 0.9, 0.4];
  let roll_index = 0;
  const samples = rolls.map(() =>
    sample_spawn_interval_ms(range, () => rolls[roll_index++])
  );
  assert.deepEqual(samples, [660, 740, 690]);
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}

console.log('spawn_cadence_test: all checks passed');
