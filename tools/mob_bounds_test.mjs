#!/usr/bin/env node
/**
 * Pure regression tests for the Tower Defense off-board mob safety helper.
 *
 * Bundles `client/src/minigames/tower_defense/mob_bounds.ts` with the client's
 * esbuild and asserts margin sizing, edge-spawn tolerance, off-board removal,
 * and non-finite coordinate handling. Run from the repository root:
 *
 *   node tools/mob_bounds_test.mjs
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
  'mob_bounds.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`mob_bounds.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'mob-bounds-'));
const bundle_path = path.join(work_dir, 'mob_bounds.mjs');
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

  const { compute_mob_off_board_margin, is_position_off_board } = await import(
    pathToFileURL(bundle_path).href
  );

  // Empty/small dimensions clamp to the minimum margin.
  assert.equal(compute_mob_off_board_margin([]), 80);
  assert.equal(compute_mob_off_board_margin([{ width: 20, height: 10 }]), 80);

  // Largest dimension (89 for dire_wolf) gets padding above its full extent.
  assert.equal(compute_mob_off_board_margin([{ width: 41, height: 24 }, { width: 89, height: 54 }]), 121);

  // Non-finite dimensions are ignored rather than poisoning the maximum.
  assert.equal(compute_mob_off_board_margin([{ width: Number.NaN, height: 50 }]), 82);

  const check = { board_width: 1400, board_height: 780, margin: 121 };

  // Edge spawns and partially-overhanging mobs stay alive.
  assert.equal(is_position_off_board(0, 742, check), false);
  assert.equal(is_position_off_board(-121, 0, check), false);
  assert.equal(is_position_off_board(1521, 780, check), false);
  assert.equal(is_position_off_board(1400, -121, check), false);

  // Just beyond the safety margin on every side is off-board.
  assert.equal(is_position_off_board(-121.1, 0, check), true);
  assert.equal(is_position_off_board(1521.1, 0, check), true);
  assert.equal(is_position_off_board(0, -121.1, check), true);
  assert.equal(is_position_off_board(0, 901.1, check), true);

  // Non-finite positions are always invalid.
  assert.equal(is_position_off_board(Number.NaN, 100, check), true);
  assert.equal(is_position_off_board(100, Number.POSITIVE_INFINITY, check), true);

  console.log('mob_bounds_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
