#!/usr/bin/env node
/**
 * Pure regression tests for the Tower Defense wave-gold projection.
 *
 * Bundles `client/src/minigames/tower_defense/wave_gold.ts` with the client's
 * esbuild and asserts the projection, cap, placement-diff, and 80% refund
 * rules. Run from the repository root:
 *
 *   node tools/td_wave_gold_test.mjs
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
  'wave_gold.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`wave_gold.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'td-wave-gold-'));
const bundle_path = path.join(work_dir, 'wave_gold.mjs');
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

  const wave_gold = await import(pathToFileURL(bundle_path).href);
  const {
    clamp_round_gold_limit,
    reset_wave_gold_state,
    add_round_earned_gold,
    compute_placement_delta,
    compute_displayed_gold
  } = wave_gold;

  const pieces = new Map([
    [
      'swordsman',
      { cost: [{ gold: 100 }], becomes: 'knight', upgrade_cost: [{ gold: 60 }, { gold: 80 }] }
    ],
    ['knight', { cost: [{ gold: 200 }] }],
    ['archer', { cost: [{ gold: 40 }] }]
  ]);

  // Limit normalization.
  assert.equal(clamp_round_gold_limit(undefined), 1000);
  assert.equal(clamp_round_gold_limit(-5), 0);
  assert.equal(clamp_round_gold_limit(750.9), 750);
  assert.equal(clamp_round_gold_limit(Number.NaN), 1000);

  // Earned gold clamps at the limit.
  let state = reset_wave_gold_state(100, 750);
  assert.deepEqual(state, {
    round_start_gold: 100,
    round_gold_limit: 750,
    round_earned_gold: 0
  });
  state = add_round_earned_gold(state, 700);
  assert.equal(state.round_earned_gold, 700);
  state = add_round_earned_gold(state, 100);
  assert.equal(state.round_earned_gold, 750);
  state = add_round_earned_gold(state, 100);
  assert.equal(state.round_earned_gold, 750);

  // Buying a unit mid-wave does not reopen bounty headroom.
  let buy_state = reset_wave_gold_state(100, 1000);
  buy_state = add_round_earned_gold(buy_state, 600);
  const buy_delta = { placement_cost: 500, refund: 0 };
  assert.equal(compute_displayed_gold(buy_state, buy_delta), 200);
  buy_state = add_round_earned_gold(buy_state, 400);
  assert.equal(buy_state.round_earned_gold, 1000);
  assert.equal(compute_displayed_gold(buy_state, buy_delta), 600);
  buy_state = add_round_earned_gold(buy_state, 400);
  assert.equal(buy_state.round_earned_gold, 1000);
  assert.equal(compute_displayed_gold(buy_state, buy_delta), 600);

  // Below cap: start + earned - cost.
  assert.equal(
    compute_displayed_gold(state, { placement_cost: 50, refund: 0 }),
    800
  );

  // Spending after the cap does not create new bounty headroom.
  assert.equal(
    compute_displayed_gold(state, { placement_cost: 200, refund: 0 }),
    650
  );
  state = add_round_earned_gold(state, 100);
  assert.equal(
    compute_displayed_gold(state, { placement_cost: 200, refund: 0 }),
    650
  );

  // Identical placement set has no cost.
  const start_swordsman = [
    { id: 'p_1', config_id: 'swordsman', level: 0 }
  ];
  assert.deepEqual(
    compute_placement_delta(start_swordsman, start_swordsman, pieces),
    { placement_cost: 0, refund: 0 }
  );

  // New placement costs full level-1 price.
  assert.deepEqual(
    compute_placement_delta(
      start_swordsman,
      [...start_swordsman, { id: 'p_2', config_id: 'archer', level: 0 }],
      pieces
    ),
    { placement_cost: 40, refund: 0 }
  );

  // Valid upgrade uses upgrade_cost[old_level], not upgrade_cost[0] forever.
  const start_upgraded_swordsman = [
    { id: 'p_1', config_id: 'swordsman', level: 1 }
  ];
  assert.deepEqual(
    compute_placement_delta(
      start_upgraded_swordsman,
      [{ id: 'p_1', config_id: 'knight', level: 2 }],
      pieces
    ),
    { placement_cost: 80, refund: 0 }
  );

  // Invalid transition costs the full new price.
  assert.deepEqual(
    compute_placement_delta(
      start_swordsman,
      [{ id: 'p_1', config_id: 'archer', level: 0 }],
      pieces
    ),
    { placement_cost: 40, refund: 0 }
  );

  // Removal refunds 80% of the wave-start cost.
  assert.deepEqual(
    compute_placement_delta(start_swordsman, [], pieces),
    { placement_cost: 0, refund: 80 }
  );

  // Place then sell the same wave nets to zero against the wave-start set.
  assert.deepEqual(
    compute_placement_delta(
      [],
      [{ id: 'p_9', config_id: 'archer', level: 0 }],
      pieces
    ),
    { placement_cost: 40, refund: 0 }
  );
  assert.deepEqual(
    compute_placement_delta(
      [],
      [],
      pieces
    ),
    { placement_cost: 0, refund: 0 }
  );

  // Zero limit earns nothing.
  const zero_state = reset_wave_gold_state(10, 0);
  const zero_after = add_round_earned_gold(zero_state, 100);
  assert.equal(zero_after.round_earned_gold, 0);
  assert.equal(
    compute_displayed_gold(zero_after, { placement_cost: 0, refund: 0 }),
    10
  );

  console.log('td_wave_gold_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
