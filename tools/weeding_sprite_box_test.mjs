#!/usr/bin/env node
/**
 * Pure regression tests for Assarter cell-sprite sizing.
 *
 * Bundles `client/src/minigames/weeding/sprite_box.ts` with the client's
 * esbuild and asserts that the rock sprite lands on exactly the same box as a
 * standard plant, that a taller authored frame shrinks only the vertical
 * overhang, and that unusable inputs degrade to the bare cell instead of
 * producing NaN/Infinity. Run from the repository root:
 *
 *   node tools/weeding_sprite_box_test.mjs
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
  'weeding',
  'sprite_box.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`sprite_box.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'weeding-sprite-box-'));
const bundle_path = path.join(work_dir, 'sprite_box.mjs');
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

  const mod = await import(pathToFileURL(bundle_path).href);
  const { sprite_box_for_cell, sprite_box_for_config, DEFAULT_SPRITE_BOX } = mod;

  const cell = 173.25;

  // Standard authored frame: cell + 2 * (30/192) * cell = 1.3125 * cell.
  const standard = sprite_box_for_cell(cell, 192, 192, 30, 30);
  assert.ok(Math.abs(standard.w - cell * 1.3125) < 1e-9, 'standard box width');
  assert.ok(Math.abs(standard.h - cell * 1.3125) < 1e-9, 'standard box height');

  // The rock is authored in the standard frame, so it must match it exactly.
  assert.deepEqual(
    sprite_box_for_config(cell, { ...DEFAULT_SPRITE_BOX }),
    standard,
    'rock must draw in the standard plant box'
  );

  // A taller authored frame shrinks only the vertical overhang (rye/sunn_hemp).
  const taller = sprite_box_for_cell(cell, 192, 256, 30, 30);
  assert.ok(Math.abs(taller.w - cell * 1.3125) < 1e-9, 'taller box width');
  assert.ok(Math.abs(taller.h - cell * 1.234375) < 1e-9, 'taller box height');
  assert.ok(taller.h < standard.h, 'taller frame must lean the height in');

  // Degenerate inputs fall back to the bare cell, never NaN/Infinity.
  for (const [label, box] of [
    ['zero render width', sprite_box_for_cell(cell, 0, 192, 30, 30)],
    ['zero render height', sprite_box_for_cell(cell, 192, 0, 30, 30)],
    ['negative render width', sprite_box_for_cell(cell, -192, 192, 30, 30)],
    ['NaN render width', sprite_box_for_cell(cell, Number.NaN, 192, 30, 30)]
  ]) {
    assert.equal(box.w, cell, `${label}: width falls back to the cell`);
    assert.equal(box.h, cell, `${label}: height falls back to the cell`);
  }

  const no_cell = sprite_box_for_cell(0, 192, 192, 30, 30);
  assert.deepEqual(no_cell, { w: 0, h: 0 }, 'unset cell size yields an empty box');
  assert.ok(
    Number.isFinite(no_cell.w) && Number.isFinite(no_cell.h),
    'unset cell size must not produce NaN/Infinity'
  );

  // Sizing is linear in the cell, so a resize keeps the same overhang ratio.
  const doubled = sprite_box_for_cell(cell * 2, 192, 192, 30, 30);
  assert.ok(Math.abs(doubled.w - standard.w * 2) < 1e-9, 'box scales with the cell');

  // Zero overlap means the sprite fills its cell exactly.
  assert.deepEqual(
    sprite_box_for_cell(cell, 192, 192, 0, 0),
    { w: cell, h: cell },
    'zero overlap yields a bare cell box'
  );

  console.log('weeding_sprite_box_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
