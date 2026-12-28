#!/usr/bin/env node
/**
 * Pure regression tests for the Tower Defense picker ordering helper.
 *
 * Bundles `client/src/minigames/tower_defense/picker_order.ts` with the
 * client's esbuild and asserts introduction ordering, missing/duplicate ids,
 * and fallback behavior. Run from the repository root:
 *
 *   node tools/td_picker_order_test.mjs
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
  'picker_order.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`picker_order.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'td-picker-order-'));
const bundle_path = path.join(work_dir, 'picker_order.mjs');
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

  const { order_picker_piece_ids } = await import(pathToFileURL(bundle_path).href);

  // Catalog order (alphabetical) is replaced by introduction order.
  assert.deepEqual(
    order_picker_piece_ids(
      ['alchemist', 'longbow_archer', 'shortbow_archer', 'swordsman'],
      ['swordsman', 'shortbow_archer', 'longbow_archer', 'alchemist']
    ),
    ['swordsman', 'shortbow_archer', 'longbow_archer', 'alchemist']
  );

  // Tower column uses its own relative introduction order.
  assert.deepEqual(
    order_picker_piece_ids(
      ['ballista', 'single_archer_tower', 'three_archer_tower'],
      ['swordsman', 'single_archer_tower', 'three_archer_tower', 'ballista']
    ),
    ['single_archer_tower', 'three_archer_tower', 'ballista']
  );

  // Missing payload falls back to catalog order.
  assert.deepEqual(
    order_picker_piece_ids(['b', 'a'], undefined),
    ['b', 'a']
  );

  // Unlisted catalog ids are appended after ordered ones in catalog order.
  assert.deepEqual(
    order_picker_piece_ids(['extra_b', 'a', 'extra_a', 'b'], ['b', 'a']),
    ['b', 'a', 'extra_b', 'extra_a']
  );

  // Order ids not in the catalog and duplicate order ids are ignored.
  assert.deepEqual(
    order_picker_piece_ids(['a', 'b'], ['missing', 'b', 'b', 'a', 'a']),
    ['b', 'a']
  );

  console.log('td_picker_order_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
