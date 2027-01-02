#!/usr/bin/env node
/**
 * Pure Tower Defense mob sprite-anchor geometry regression.
 *
 * Bundles `mob_anchor.ts` and asserts the default anchor, explicit/fallback
 * resolution, padded-image geometry, anchor-to-centre mapping, visual-size
 * preservation, and padded display dimensions.
 *
 * Run from the repository root:
 *
 *   node tools/mob_anchor_test.mjs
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
  'mob_anchor.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`source not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'mob-anchor-'));
const bundle_path = path.join(work_dir, 'bundle.mjs');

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

  const {
    DEFAULT_MOB_ANCHOR,
    resolve_mob_anchor,
    compute_mob_anchor_geometry
  } = await import(pathToFileURL(bundle_path).href);

  assert.deepEqual(DEFAULT_MOB_ANCHOR, { x: 0.5, y: 0.95 });
  assert.deepEqual(resolve_mob_anchor({}), DEFAULT_MOB_ANCHOR);
  assert.deepEqual(
    resolve_mob_anchor({ anchor: { x: Number.NaN, y: 0.5 } }),
    DEFAULT_MOB_ANCHOR,
    'non-finite anchor falls back to the mob default'
  );
  assert.deepEqual(
    resolve_mob_anchor({ anchor: { x: 0.5, y: Number.POSITIVE_INFINITY } }),
    DEFAULT_MOB_ANCHOR,
    'infinite anchor coordinate falls back to the mob default'
  );
  assert.deepEqual(
    resolve_mob_anchor({ anchor: { x: 0.25, y: 0.8 } }),
    { x: 0.25, y: 0.8 },
    'explicit anchor is preserved'
  );

  // Default: bottom-centre 5% up. The raw image sits at the canvas top-left
  // and the padded canvas extends below it so the anchor is the centre.
  const default_geometry = compute_mob_anchor_geometry(100, 80, 40, 30, DEFAULT_MOB_ANCHOR);
  assert.equal(default_geometry.source_padded_width, 100);
  assert.equal(default_geometry.source_padded_height, 152);
  assert.equal(default_geometry.source_draw_x, 0);
  assert.equal(default_geometry.source_draw_y, 0);
  assert.ok(Math.abs(default_geometry.padded_display_width - 40) < 1e-9);
  assert.ok(Math.abs(default_geometry.padded_display_height - 57) < 1e-9);

  // Anchor maps to the padded source image centre.
  const assert_anchor_centred = (geometry, raw_width, raw_height, anchor) => {
    assert.ok(
      Math.abs(geometry.source_draw_x + anchor.x * raw_width - geometry.source_padded_width / 2) < 1e-9,
      'anchor x maps to padded centre'
    );
    assert.ok(
      Math.abs(geometry.source_draw_y + anchor.y * raw_height - geometry.source_padded_height / 2) < 1e-9,
      'anchor y maps to padded centre'
    );
    // Visible art size is preserved after SimpleGame scales the padded image.
    assert.ok(
      Math.abs(raw_width * (geometry.padded_display_width / geometry.source_padded_width) - geometry.visual_width) < 1e-9,
      'visible width preserved'
    );
    assert.ok(
      Math.abs(raw_height * (geometry.padded_display_height / geometry.source_padded_height) - geometry.visual_height) < 1e-9,
      'visible height preserved'
    );
  };
  assert_anchor_centred(default_geometry, 100, 80, DEFAULT_MOB_ANCHOR);

  const anchor_cases = [
    { x: 0, y: 0 },
    { x: 1, y: 1 },
    { x: 0.25, y: 0.75 },
    { x: 0.5, y: 1.0 }
  ];
  for (const anchor of anchor_cases) {
    const geometry = compute_mob_anchor_geometry(101, 83, 52, 40, anchor);
    assert_anchor_centred(geometry, 101, 83, anchor);
    assert.equal(geometry.visual_width, 52);
    assert.equal(geometry.visual_height, 40);
    assert.ok(geometry.source_draw_x >= -1e-9 && geometry.source_draw_x <= geometry.source_padded_width, 'draw x within padded canvas');
    assert.ok(geometry.source_draw_y >= -1e-9 && geometry.source_draw_y <= geometry.source_padded_height, 'draw y within padded canvas');
  }

  // Asymmetric anchor exact values.
  const asymmetric = compute_mob_anchor_geometry(100, 80, 40, 30, { x: 0.25, y: 0.75 });
  assert.equal(asymmetric.source_padded_width, 150);
  assert.equal(asymmetric.source_padded_height, 120);
  assert.equal(asymmetric.source_draw_x, 50);
  assert.equal(asymmetric.source_draw_y, 0);

  // Degenerate inputs fall back to safe geometry rather than NaN/zero sizes.
  const degenerate = compute_mob_anchor_geometry(0, -1, 0, 0, { x: 0.5, y: 0.95 });
  assert.ok(Number.isFinite(degenerate.padded_display_width));
  assert.ok(Number.isFinite(degenerate.padded_display_height));
  assert.ok(degenerate.source_padded_width >= 1);
  assert.ok(degenerate.source_padded_height >= 1);
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}

console.log('mob_anchor_test: ok');
