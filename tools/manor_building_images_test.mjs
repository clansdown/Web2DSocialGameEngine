#!/usr/bin/env node
/**
 * Pure client-side building sprite resolution regression.
 *
 * Bundles `manor_building_images.ts` and asserts level-indexed completed art
 * lookup, under-construction target-level resolution (stored level + 1),
 * clamping/fallbacks, and cache-key changes.
 *
 * Run from the repository root:
 *
 *   node tools/manor_building_images_test.mjs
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
  'manor',
  'manor_building_images.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`source not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'manor-building-images-'));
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
    resolve_completed_building_image,
    resolve_construction_building_image,
    building_sprite_cache_key,
    resolve_building_sprite
  } = await import(pathToFileURL(bundle_path).href);

  const config = {
    image: '/images/manor/buildings/manor_house_1.png',
    construction_image: '/images/manor/buildings/manor_house_1-construction.png',
    max_level: 4,
    level_images: [
      '/images/manor/buildings/manor_house_1.png',
      '/images/manor/buildings/manor_house_2.png',
      '/images/manor/buildings/manor_house_3.png',
      '/images/manor/buildings/manor_house_4.webp'
    ],
    level_construction_images: [
      '/images/manor/buildings/manor_house_1-construction.png',
      '/images/manor/buildings/manor_house_2-construction.png',
      '/images/manor/buildings/manor_house_3-construction.webp',
      '/images/manor/buildings/manor_house_4-construction.png'
    ]
  };

  assert.equal(
    resolve_completed_building_image(config, 1),
    '/images/manor/buildings/manor_house_1.png'
  );
  assert.equal(
    resolve_completed_building_image(config, 4),
    '/images/manor/buildings/manor_house_4.webp'
  );
  assert.equal(
    resolve_completed_building_image(config, 0),
    '/images/manor/buildings/manor_house_1.png',
    'level 0 clamps to level 1'
  );
  assert.equal(
    resolve_completed_building_image(config, 99),
    '/images/manor/buildings/manor_house_4.webp',
    'level above max_level clamps to max_level'
  );
  assert.equal(
    resolve_construction_building_image(config, 2),
    '/images/manor/buildings/manor_house_2-construction.png'
  );

  const fallback = {
    image: '/images/b/building.png',
    construction_image: '/images/b/building-construction.png',
    max_level: 3
  };
  assert.equal(
    resolve_completed_building_image(fallback, 2),
    '/images/b/building.png',
    'missing level_images falls back to image'
  );
  assert.equal(
    resolve_construction_building_image(fallback, 2),
    '/images/b/building-construction.png',
    'missing level_construction_images falls back to construction_image'
  );

  const completed_1 = resolve_building_sprite(config, 'home_base', 1, false);
  assert.equal(completed_1.url, '/images/manor/buildings/manor_house_1.png');
  const upgrade_1_to_2 = resolve_building_sprite(config, 'home_base', 1, true);
  assert.equal(
    upgrade_1_to_2.url,
    '/images/manor/buildings/manor_house_2-construction.png',
    'level 1 under construction resolves target level 2'
  );
  const new_build = resolve_building_sprite(config, 'home_base', 0, true);
  assert.equal(
    new_build.url,
    '/images/manor/buildings/manor_house_1-construction.png',
    'level 0 under construction resolves target level 1'
  );
  const completed_2 = resolve_building_sprite(config, 'home_base', 2, false);
  assert.equal(completed_2.url, '/images/manor/buildings/manor_house_2.png');

  assert.notEqual(
    completed_1.cache_key,
    upgrade_1_to_2.cache_key,
    'cache key changes across completed/construction state'
  );
  assert.notEqual(
    completed_1.cache_key,
    completed_2.cache_key,
    'cache key changes when the resolved URL changes'
  );
  assert.equal(
    building_sprite_cache_key('home_base', completed_1.url, false),
    completed_1.cache_key,
    'cache key is stable for the same inputs'
  );

  console.log('manor_building_images_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
