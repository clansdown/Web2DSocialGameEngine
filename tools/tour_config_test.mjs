#!/usr/bin/env node
/**
 * Policy regression tests for the guided-tour and Assarter campaign configs.
 *
 * Asserts the Ravenest-specific choices that SimpleGame cannot enforce:
 * read-only Assarter targets, interactive pointer opt-ins, tour dim contrast,
 * and the Wildlands rock debut level.
 *
 * Run from the repository root:
 *
 *   node tools/tour_config_test.mjs
 */

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const expected_dim_color = 'rgba(8, 10, 14, 0.45)';

/**
 * Reads and parses a repository JSON file.
 *
 * @param relative_path - Path relative to the repository root
 * @returns Parsed JSON value
 */
function read_json(relative_path) {
  return JSON.parse(readFileSync(path.join(repo_root, relative_path), 'utf8'));
}

/**
 * Returns a tour by ID, failing when it is missing.
 *
 * @param tours - Parsed tours.json
 * @param tour_id - Tour ID
 * @returns Tour definition
 */
function find_tour(tours, tour_id) {
  const tour = tours.tours.find(candidate => candidate.id === tour_id);
  assert.ok(tour, `missing tour ${tour_id}`);
  return tour;
}

/**
 * Returns a step by ID, failing when it is missing.
 *
 * @param tour - Tour definition
 * @param step_id - Step ID
 * @returns Tour step definition
 */
function find_step(tour, step_id) {
  const step = tour.steps.find(candidate => candidate.id === step_id);
  assert.ok(step, `missing step ${tour.id}.${step_id}`);
  return step;
}

const tours = read_json('game/config/tours.json');
const wildlands = read_json('game/config/weeding/wildlands_marche.json');

assert.equal(tours.tours.length, 10, 'expected 10 guided tours');

for (const tour of tours.tours) {
  assert.equal(
    tour.theme?.dim_color,
    expected_dim_color,
    `${tour.id} must use the lighter tour dim`
  );
  for (const step of tour.steps) {
    assert.ok(
      !(step.target && step.interaction === 'blocked'),
      `${tour.id}.${step.id} has a target but is blocked; use blocked-target`
    );
  }
}

const expected_blocked_target_steps = {
  wd_first_furrow: ['entry', 'sickle', 'actions', 'spread', 'par', 'finish'],
  wd_two_tools: ['scythe', 'switching', 'spread'],
  wd_billhook: ['billhook', 'patience'],
  wd_seed_bag: ['seed_bag', 'hold', 'action'],
  wd_brambles: ['billhook', 'mixed'],
  wd_axe: ['axe', 'priorities'],
  wd_mattock: ['mattock', 'durability'],
  wd_briar_root: ['mattock', 'strikes'],
  wd_sunn_hemp: ['hemp', 'rye', 'front']
};

let blocked_target_count = 0;
for (const [tour_id, step_ids] of Object.entries(expected_blocked_target_steps)) {
  const tour = find_tour(tours, tour_id);
  const intro = find_step(tour, 'intro');
  assert.equal(intro.target, undefined, `${tour_id}.intro must have no target`);
  assert.equal(intro.interaction, 'blocked', `${tour_id}.intro must be blocked`);
  assert.equal(intro.pointer, undefined, `${tour_id}.intro must have no pointer`);

  const first_cut = tour_id === 'wd_first_furrow'
    ? find_step(tour, 'first_cut')
    : null;
  if (first_cut) {
    assert.equal(first_cut.interaction, 'target', 'first_cut must stay interactive');
    assert.equal(first_cut.advance_on_target_press, true, 'first_cut must advance on target press');
    assert.equal(first_cut.pointer, true, 'first_cut must opt into a pointer');
  }

  for (const step_id of step_ids) {
    const step = find_step(tour, step_id);
    assert.ok(step.target, `${tour_id}.${step_id} must have a target`);
    assert.equal(
      step.interaction,
      'blocked-target',
      `${tour_id}.${step_id} must use the read-only target mode`
    );
    assert.equal(
      step.pointer,
      undefined,
      `${tour_id}.${step_id} must not opt into a pointer`
    );
    blocked_target_count++;
  }
}
assert.equal(blocked_target_count, 25, 'expected 25 read-only Assarter target steps');

const td = find_tour(tours, 'td_first_steps');
const td_intro = find_step(td, 'intro');
assert.equal(td_intro.target, undefined, 'td_first_steps.intro must have no target');
assert.equal(td_intro.interaction, 'blocked', 'td_first_steps.intro must be blocked');
assert.equal(td_intro.pointer, undefined, 'td_first_steps.intro must have no pointer');

const expected_td_pointers = new Set(['picker', 'placement_area', 'wave_button', 'help']);
for (const step of td.steps) {
  if (!step.target) continue;
  assert.equal(
    step.interaction,
    'passthrough',
    `td_first_steps.${step.id} must stay passthrough`
  );
  assert.equal(
    step.pointer,
    expected_td_pointers.has(step.id) ? true : undefined,
    `td_first_steps.${step.id} pointer policy`
  );
}

for (const level_id of ['1', '2', '3', '4', '5', '6', '7']) {
  const level = wildlands.levels[level_id];
  assert.ok(level, `missing Wildlands level ${level_id}`);
  assert.equal(
    level.rock_probability,
    0,
    `Wildlands level ${level_id} must not generate rocks`
  );
}

for (const level_id of ['8', '9']) {
  const level = wildlands.levels[level_id];
  assert.ok(level, `missing Wildlands level ${level_id}`);
  const probability = level.rock_probability;
  assert.ok(
    probability === undefined || probability === 0.08,
    `Wildlands level ${level_id} must use the default rock probability`
  );
}

console.log('tour_config_test: ok');
