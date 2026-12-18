#!/usr/bin/env node
/**
 * Manor guided-tour target regression.
 *
 * Bundles the manor target module and the shared registry, registers the manor
 * IDs with sentinel objects, and asserts that every `target_id` authored in
 * `game/config/tours.json` for `manor_first_steps` actually resolves. This is
 * the cheap guard against a config/registry rename drifting apart; the runtime
 * preflight would otherwise only surface it when a player reaches the manor.
 *
 * Run from the repository root:
 *
 *   node tools/manor_tour_targets_test.mjs
 */
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const esbuild = path.join(repo_root, 'client', 'node_modules', '.bin', 'esbuild');
const registry_source = path.join(repo_root, 'client', 'src', 'lib', 'tours', 'tour_targets.ts');
const targets_source = path.join(repo_root, 'client', 'src', 'manor', 'manor_tour_targets.ts');

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
for (const source of [registry_source, targets_source]) {
  if (!existsSync(source)) {
    console.error(`source not found at ${source}`);
    process.exit(2);
  }
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'manor-tour-targets-'));
const entry_path = path.join(work_dir, 'entry.ts');
const bundle_path = path.join(work_dir, 'bundle.mjs');
writeFileSync(
  entry_path,
  [
    `export { create_tour_target_registry } from ${JSON.stringify(registry_source)};`,
    `export { register_manor_tour_targets } from ${JSON.stringify(targets_source)};`,
    ''
  ].join('\n')
);

try {
  const result = spawnSync(
    esbuild,
    [entry_path, '--bundle', '--format=esm', '--platform=node', `--outfile=${bundle_path}`],
    { encoding: 'utf8' }
  );
  if (result.status !== 0) {
    console.error(result.stderr || result.stdout);
    process.exit(2);
  }

  const { create_tour_target_registry, register_manor_tour_targets } =
    await import(pathToFileURL(bundle_path).href);

  const registry = create_tour_target_registry();
  const button = { kind: 'sentinel-button' };
  const column = { kind: 'sentinel-column' };
  const manor_house = { kind: 'sentinel-manor' };
  register_manor_tour_targets(registry, {
    board_width: 20000,
    board_height: 20000,
    hud_column: column,
    build_palette: column,
    build_button: button,
    economy_button: button,
    production_button: button,
    retinue_button: button,
    reeve_button: button,
    main_button: button,
    build_buttons: new Map([['villein', button]]),
    manor_house: () => manor_house
  });

  const registered_ids = new Set(registry.list_ids());
  assert.ok(registered_ids.has('manor.board'), 'manor.board must be registered');
  assert.ok(registered_ids.has('manor.manor_house'), 'manor.manor_house must be registered');
  assert.ok(registered_ids.has('manor.hud'), 'manor.hud must be registered');
  assert.ok(
    registered_ids.has('manor.building:*'),
    'the manor.building family must be registered'
  );
  assert.equal(
    registry.resolve('manor.building:villein'),
    button,
    'the manor.building family must resolve a palette button'
  );
  assert.equal(
    registry.resolve('manor.building:not_a_building'),
    null,
    'an unknown palette type must not resolve'
  );

  for (const id of registered_ids) {
    if (id.endsWith(':*')) continue;
    assert.ok(registry.resolve(id), `registered target ${id} must resolve`);
  }

  const tours = JSON.parse(
    readFileSync(path.join(repo_root, 'game', 'config', 'tours.json'), 'utf8')
  );
  const manor_tour = tours.tours.find((tour) => tour.id === 'manor_first_steps');
  assert.ok(manor_tour, 'tours.json must define manor_first_steps');
  assert.equal(manor_tour.game, 'manor', 'manor_first_steps must belong to the manor game');

  let used_ids = 0;
  for (const step of manor_tour.steps) {
    if (step.target?.kind !== 'target_id') continue;
    used_ids += 1;
    assert.ok(
      registry.resolve(step.target.id),
      `manor_first_steps.${step.id} targets unregistered id ${step.target.id}`
    );
  }
  assert.ok(used_ids >= 6, `expected at least six manor target steps, got ${used_ids}`);

  console.log('manor_tour_targets_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
