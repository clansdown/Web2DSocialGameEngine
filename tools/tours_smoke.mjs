#!/usr/bin/env node
/**
 * Guided-tour catalog/progress smoke test.
 *
 * Verifies catalog retrieval, empty progress, start/finish/skip precedence,
 * stale replay suppression, catalog validation errors, and ownership. Also
 * covers the manor onboarding pair: the `manor_first_steps` catalog entry and
 * the `acknowledgeManorIntro` / `getPlayerState.manor_intro_seen` round trip.
 *
 * Usage: node tools/tours_smoke.mjs --port 3401
 */
import { readFileSync } from 'node:fs';

const args = process.argv.slice(2);
const port_index = args.indexOf('--port');
const port = port_index >= 0 ? parseInt(args[port_index + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;

function safe_words(file) {
  return readFileSync(new URL(`../game/config/${file}`, import.meta.url), 'utf8')
    .split('\n')
    .map((value) => value.trim())
    .filter(Boolean);
}

function fail(message) {
  console.error('TOURS SMOKE FAILED:', message);
  process.exit(2);
}

function expect(condition, message) {
  if (!condition) fail(message);
}

async function post(path, body, headers = {}) {
  const response = await fetch(`${base}/api/${path}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', ...headers },
    body: JSON.stringify(body)
  });
  return await response.json();
}

function auth(token) {
  return { Authorization: `Bearer ${token}` };
}

const words1 = safe_words('safe_words_1.txt');
const words2 = safe_words('safe_words_2.txt');
const username = `tours_${Date.now().toString(36)}`;
const password = 'tours_smoke_pass_123';

const created = await post('createAccount', { username, password, language: 'en' });
expect(!created.error, `createAccount: ${JSON.stringify(created)}`);
const account_token = created.session?.access_token;
expect(account_token, 'createAccount did not return a session token');

const character_response = await post('createCharacter', {
  word1: words1[0],
  word2: words2[0],
  sex: 'male'
}, auth(account_token));
expect(!character_response.error, `createCharacter: ${JSON.stringify(character_response)}`);
const character_id = character_response.data?.id;
expect(character_id > 0, 'createCharacter did not return a character id');

const catalog = await post('getTourCatalog', { game: 'tower_defense' }, auth(account_token));
expect(!catalog.error, `getTourCatalog: ${JSON.stringify(catalog)}`);
const tour = catalog.data?.tours?.find((entry) => entry.id === 'td_first_steps');
expect(tour, 'catalog missing td_first_steps');

const weeding_catalog = await post('getTourCatalog', { game: 'weeding' }, auth(account_token));
expect(!weeding_catalog.error, `weeding getTourCatalog: ${JSON.stringify(weeding_catalog)}`);
const weeding_tours = weeding_catalog.data?.tours ?? [];
expect(weeding_tours.length === 10, `expected ten weeding tours, got ${weeding_tours.length}`);
const weeding_ids = [
  'wd_first_furrow',
  'wd_two_tools',
  'wd_billhook',
  'wd_seed_bag',
  'wd_brambles',
  'wd_axe',
  'wd_mattock',
  'wd_briar_root',
  'wd_sunn_hemp'
];
for (let level = 1; level <= 9; level++) {
  const level_tour = weeding_tours.find((entry) => entry.id === weeding_ids[level - 1]);
  expect(level_tour, `catalog missing ${weeding_ids[level - 1]}`);
  expect(
    Array.isArray(level_tour.level_ids) &&
      level_tour.level_ids.length === 1 &&
      level_tour.level_ids[0] === level,
    `${level_tour.id} must target only level ${level}`
  );
  expect(level_tour.auto_start === true, `${level_tour.id} must auto-start`);
  expect(level_tour.pause === false, `${level_tour.id} must not pause`);
  expect(level_tour.close_on_escape === false, `${level_tour.id} must not close on Escape`);
  expect(level_tour.controls?.skip === false, `${level_tour.id} must hide Skip`);
  expect(Array.isArray(level_tour.steps) && level_tour.steps.length > 0,
    `${level_tour.id} has no steps`);
}

const harvest_tour = weeding_tours.find((entry) => entry.id === 'wd_first_harvest');
expect(harvest_tour, 'catalog missing wd_first_harvest');
expect(harvest_tour.auto_start === false, 'wd_first_harvest must not auto-start');
expect(
  Array.isArray(harvest_tour.level_ids) &&
    harvest_tour.level_ids.length === 1 &&
    harvest_tour.level_ids[0] === 1,
  'wd_first_harvest must target only level 1'
);
expect(harvest_tour.steps?.length === 1, 'wd_first_harvest must have one step');
expect(
  harvest_tour.steps[0]?.target?.id === 'wd.finish_button',
  'wd_first_harvest must target the Finished button'
);

const manor_catalog = await post('getTourCatalog', { game: 'manor' }, auth(account_token));
expect(!manor_catalog.error, `manor getTourCatalog: ${JSON.stringify(manor_catalog)}`);
const manor_tours = manor_catalog.data?.tours ?? [];
expect(manor_tours.length === 1, `expected one manor tour, got ${manor_tours.length}`);
const manor_tour = manor_tours[0];
expect(manor_tour.id === 'manor_first_steps', `unexpected manor tour ${manor_tour.id}`);
expect(manor_tour.auto_start === true, 'manor_first_steps must auto-start');
expect(manor_tour.rearm_on_version === false,
  'manor_first_steps must never re-arm on a version bump');
expect(manor_tour.level_ids === undefined, 'manor_first_steps must not be level scoped');
expect(Array.isArray(manor_tour.steps) && manor_tour.steps.length === 7,
  `manor_first_steps must have seven steps, got ${manor_tour.steps?.length}`);
expect(manor_tour.steps[0]?.target === undefined && manor_tour.steps[0]?.interaction === 'blocked',
  'manor_first_steps.intro must be a plain card');
for (const step of manor_tour.steps.slice(1)) {
  expect(step.target?.kind === 'target_id', `manor_first_steps.${step.id} needs a target id`);
  expect(step.interaction === 'blocked-target',
    `manor_first_steps.${step.id} must be read-only`);
  expect(step.pointer === undefined, `manor_first_steps.${step.id} must not use a pointer`);
}

expect(Number.isInteger(tour.version) && tour.version > 0,
  `expected a positive td_first_steps version, got ${tour.version}`);
const tour_version = tour.version;
expect(Array.isArray(tour.steps) && tour.steps.length > 0, 'tour has no steps');

const empty = await post('getTourProgress', { character_id }, auth(account_token));
expect(!empty.error, `getTourProgress empty: ${JSON.stringify(empty)}`);
expect(Array.isArray(empty.data?.tours) && empty.data.tours.length === 0,
  'new character should have no tour progress');

const started = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version,
  status: 'started',
  last_step_index: 0
}, auth(account_token));
expect(!started.error, `update started: ${JSON.stringify(started)}`);
expect(started.data?.tour?.status === 'started', 'started status was not stored');

const completed = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version,
  status: 'completed',
  last_step_index: tour.steps.length - 1
}, auth(account_token));
expect(!completed.error, `update completed: ${JSON.stringify(completed)}`);
expect(completed.data?.tour?.status === 'completed', 'completed status was not stored');

const replay = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version,
  status: 'started',
  last_step_index: 0
}, auth(account_token));
expect(!replay.error, `update replay: ${JSON.stringify(replay)}`);
expect(replay.data?.tour?.status === 'completed',
  'same-version replay must not downgrade completed to started');

const skipped = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version,
  status: 'skipped',
  last_step_index: 2
}, auth(account_token));
expect(!skipped.error, `update skipped: ${JSON.stringify(skipped)}`);
expect(skipped.data?.tour?.status === 'completed',
  'same-version skip must not downgrade completed');

const after = await post('getTourProgress', { character_id }, auth(account_token));
expect(!after.error, `getTourProgress after: ${JSON.stringify(after)}`);
expect(after.data?.tours?.length === 1, 'expected exactly one progress row');
expect(after.data.tours[0].status === 'completed', 'stored status changed unexpectedly');

const unknown = await post('updateTourProgress', {
  character_id,
  tour_id: 'does_not_exist',
  tour_version,
  status: 'started',
  last_step_index: 0
}, auth(account_token));
expect(unknown.error === 'unknown_tour', `expected unknown_tour, got ${JSON.stringify(unknown)}`);

const future = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version: tour_version + 1,
  status: 'started',
  last_step_index: 0
}, auth(account_token));
expect(future.error === 'tour_version_mismatch',
  `expected tour_version_mismatch, got ${JSON.stringify(future)}`);

const bad_step = await post('updateTourProgress', {
  character_id,
  tour_id: 'td_first_steps',
  tour_version,
  status: 'started',
  last_step_index: 9999
}, auth(account_token));
expect(bad_step.error === 'invalid_step_index',
  `expected invalid_step_index, got ${JSON.stringify(bad_step)}`);

const wrong_character = await post('getTourProgress', { character_id: 999999999 }, auth(account_token));
expect(wrong_character.error, 'unknown character must be rejected');

const state_before = await post('getPlayerState', { character_id }, auth(account_token));
expect(!state_before.error, `getPlayerState before: ${JSON.stringify(state_before)}`);
expect(state_before.data?.manor_intro_seen !== true, 'manor intro must start unseen');

const ack = await post('acknowledgeManorIntro', { character_id }, auth(account_token));
expect(!ack.error, `acknowledgeManorIntro: ${JSON.stringify(ack)}`);
const state_after = await post('getPlayerState', { character_id }, auth(account_token));
expect(!state_after.error, `getPlayerState after: ${JSON.stringify(state_after)}`);
expect(state_after.data?.manor_intro_seen === true, 'manor intro was not marked seen');

const ack_again = await post('acknowledgeManorIntro', { character_id }, auth(account_token));
expect(!ack_again.error, 'acknowledgeManorIntro must be idempotent');

const ack_wrong = await post('acknowledgeManorIntro', { character_id: 999999999 },
  auth(account_token));
expect(ack_wrong.error, 'acknowledgeManorIntro must reject an unowned character');

const manor_started = await post('updateTourProgress', {
  character_id,
  tour_id: 'manor_first_steps',
  tour_version: manor_tour.version,
  status: 'started',
  last_step_index: 0
}, auth(account_token));
expect(!manor_started.error, `manor update started: ${JSON.stringify(manor_started)}`);

const manor_completed = await post('updateTourProgress', {
  character_id,
  tour_id: 'manor_first_steps',
  tour_version: manor_tour.version,
  status: 'completed',
  last_step_index: manor_tour.steps.length - 1
}, auth(account_token));
expect(!manor_completed.error, `manor update completed: ${JSON.stringify(manor_completed)}`);

const final_progress = await post('getTourProgress', { character_id }, auth(account_token));
expect(!final_progress.error, `getTourProgress final: ${JSON.stringify(final_progress)}`);
const manor_row = final_progress.data?.tours?.find((entry) => entry.tour_id === 'manor_first_steps');
expect(manor_row?.status === 'completed', 'manor progress was not stored as completed');

console.log('Tours smoke PASSED');
