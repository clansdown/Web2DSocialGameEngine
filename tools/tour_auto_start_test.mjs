#!/usr/bin/env node
/**
 * Pure regression tests for guided-tour auto-start.
 *
 * Bundles `client/src/lib/tours/tour_auto_start.ts` with the client's esbuild
 * and asserts that a same-version `started` row re-arms auto-start after a
 * reload while `completed`/`skipped` remain terminal.
 *
 * Run from the repository root:
 *
 *   node tools/tour_auto_start_test.mjs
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
  'lib',
  'tours',
  'tour_auto_start.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`tour_auto_start.ts not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'tour-auto-start-'));
const bundle_path = path.join(work_dir, 'tour_auto_start.mjs');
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

  const { should_auto_start_tour, should_show_tour_once } = await import(pathToFileURL(bundle_path).href);

  const definition = {
    id: 'td_first_steps',
    game: 'tower_defense',
    version: 2,
    priority: 100,
    auto_start: true,
    pause: false,
    steps: []
  };
  const started = {
    tour_id: 'td_first_steps',
    tour_version: 2,
    status: 'started',
    last_step_index: 0,
    first_seen_at: 100,
    updated_at: 100
  };
  const completed = { ...started, status: 'completed', last_step_index: 3 };
  const skipped = { ...started, status: 'skipped', last_step_index: 1 };

  assert.equal(
    should_auto_start_tour({ ...definition, auto_start: false }, {}),
    false,
    'auto_start=false must never auto-start'
  );
  assert.equal(
    should_auto_start_tour(definition, {}),
    true,
    'no row must auto-start'
  );
  assert.equal(
    should_auto_start_tour(definition, { td_first_steps: started }),
    true,
    'a same-version started row must re-arm after reload'
  );
  assert.equal(
    should_auto_start_tour(definition, { td_first_steps: completed }),
    false,
    'a same-version completed row must stay terminal'
  );
  assert.equal(
    should_auto_start_tour(definition, { td_first_steps: skipped }),
    false,
    'a same-version skipped row must stay terminal'
  );
  assert.equal(
    should_auto_start_tour(definition, {
      td_first_steps: { ...completed, tour_version: 1 }
    }),
    true,
    'an older terminal row must re-arm after a version bump'
  );
  assert.equal(
    should_auto_start_tour(definition, {
      td_first_steps: { ...started, tour_version: 3 }
    }),
    false,
    'a newer progress row must suppress auto-start'
  );
  assert.equal(
    should_auto_start_tour(definition, { other_tour: completed }),
    true,
    'a different tour row must not affect this tour'
  );

  const event_tour = { ...definition, id: 'wd_first_harvest', auto_start: false };
  const event_started = { ...started, tour_id: 'wd_first_harvest' };
  const event_completed = { ...event_started, status: 'completed', last_step_index: 0 };

  assert.equal(
    should_show_tour_once(event_tour, {}),
    true,
    'an event tour with no row must be shown'
  );
  assert.equal(
    should_show_tour_once(event_tour, { wd_first_harvest: event_started }),
    true,
    'an event tour with a started row must be shown again'
  );
  assert.equal(
    should_show_tour_once(event_tour, { wd_first_harvest: event_completed }),
    false,
    'an event tour with a completed row must stay hidden'
  );
  assert.equal(
    should_show_tour_once(event_tour, {
      wd_first_harvest: { ...event_completed, status: 'skipped' }
    }),
    false,
    'an event tour with a skipped row must stay hidden'
  );
  assert.equal(
    should_show_tour_once(event_tour, {
      wd_first_harvest: { ...event_completed, tour_version: 0 }
    }),
    true,
    'an event tour with an older terminal row must be shown again'
  );
  assert.equal(
    should_show_tour_once(event_tour, {
      wd_first_harvest: { ...event_started, tour_version: 99 }
    }),
    false,
    'an event tour with a newer row must stay hidden'
  );
  assert.equal(
    should_auto_start_tour(event_tour, {}),
    false,
    'an event tour must never auto-start even with no row'
  );

  const once_definition = { ...definition, id: 'manor_first_steps', rearm_on_version: false };
  const once_started = { ...started, tour_id: 'manor_first_steps' };
  const once_completed = { ...once_started, status: 'completed', last_step_index: 6 };
  const once_skipped = { ...once_started, status: 'skipped', last_step_index: 2 };

  assert.equal(
    should_auto_start_tour(once_definition, {}),
    true,
    'a one-shot tour with no row must auto-start'
  );
  assert.equal(
    should_auto_start_tour(once_definition, { manor_first_steps: once_completed }),
    false,
    'a one-shot tour must stay terminal for the same version'
  );
  assert.equal(
    should_auto_start_tour(once_definition, {
      manor_first_steps: { ...once_completed, tour_version: 1 }
    }),
    false,
    'a one-shot tour must stay terminal after a version bump'
  );
  assert.equal(
    should_auto_start_tour(once_definition, {
      manor_first_steps: { ...once_skipped, tour_version: 1 }
    }),
    false,
    'a skipped one-shot tour must stay terminal after a version bump'
  );
  assert.equal(
    should_auto_start_tour(once_definition, {
      manor_first_steps: { ...once_started, tour_version: 1 }
    }),
    true,
    'a started one-shot tour must re-arm after an interrupted run'
  );
  assert.equal(
    should_auto_start_tour(once_definition, {
      manor_first_steps: { ...once_completed, tour_version: 9 }
    }),
    false,
    'a newer one-shot row must stay terminal'
  );
  assert.equal(
    should_show_tour_once(once_definition, { manor_first_steps: once_completed }),
    false,
    'should_show_tour_once must follow the one-shot terminal rule'
  );

  console.log('tour_auto_start_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
