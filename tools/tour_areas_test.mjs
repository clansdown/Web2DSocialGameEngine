#!/usr/bin/env node
/**
 * Pure regression tests for Tower Defense guided-tour area geometry.
 *
 * Bundles `client/src/minigames/tower_defense/tour_areas.ts` with the client's
 * esbuild and asserts the active-map spawn/destination bounds, path padding,
 * board-edge clamping, and degenerate fallbacks.
 *
 * Run from the repository root:
 *
 *   node tools/tour_areas_test.mjs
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
  'tour_areas.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`tour_areas.ts not found at ${source}`);
  process.exit(2);
}

/**
 * Returns a blank BoardMapData-shaped fixture.
 *
 * @param overrides - Fields to merge into the fixture
 * @returns Fixture object
 */
function map_fixture(overrides = {}) {
  return {
    imageFilename: '',
    spawnPoints: [],
    paths: [],
    intersections: [],
    exclusionZones: [],
    endPoints: [],
    ...overrides
  };
}

/**
 * Asserts that a rectangle matches expected values within a small tolerance.
 *
 * @param actual - Actual rectangle
 * @param expected - Expected rectangle
 * @param label - Assertion label
 */
function assert_rect_close(actual, expected, label) {
  assert.ok(actual, `${label}: expected a rectangle, got null`);
  for (const field of ['x', 'y', 'width', 'height']) {
    assert.ok(
      Math.abs(actual[field] - expected[field]) < 0.01,
      `${label}: ${field} expected ${expected[field]}, got ${actual[field]}`
    );
  }
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'tour-areas-'));
const bundle_path = path.join(work_dir, 'tour_areas.mjs');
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

  const { compute_spawn_area, compute_destination_area } = await import(
    pathToFileURL(bundle_path).href
  );

  const map_10 = map_fixture({
    spawnPoints: [
      {
        id: 'spawn',
        label: 'Spawn 1',
        x: 0,
        y: 660.0760690789474,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'spawn_path'
      }
    ],
    paths: [
      {
        id: 'spawn_path',
        label: 'Spawn path',
        waypoints: [
          { x: 0, y: 660.0760690789474 },
          { x: 35.69078947368421, y: 661.2253289473684 }
        ]
      },
      {
        id: 'end_path',
        label: 'End path',
        waypoints: [
          { x: 1348.1907894736842, y: 138.31208881578954 },
          { x: 1396.546052631579, y: 134.86430921052633 }
        ],
        endAtEndPointId: 'end'
      }
    ],
    endPoints: [
      {
        id: 'end',
        label: 'End 1',
        x: 1396.546052631579,
        y: 134.86430921052633
      }
    ]
  });

  assert_rect_close(
    compute_spawn_area(map_10, 1400, 780, 30),
    { x: 0, y: 630.076, width: 65.691, height: 61.149 },
    'map_10 spawn'
  );
  assert_rect_close(
    compute_destination_area(map_10, 1400, 780, 30),
    { x: 1318.191, y: 104.864, width: 81.809, height: 63.448 },
    'map_10 destination'
  );

  const map_1 = map_fixture({
    spawnPoints: [
      {
        id: 'spawn',
        label: 'Spawn 1',
        x: 1.151315789473684,
        y: 249.79029605263162,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'path'
      }
    ],
    paths: [
      {
        id: 'path',
        label: 'Path',
        waypoints: [
          { x: 1.151315789473684, y: 249.79029605263162 },
          { x: 86.34868421052632, y: 240.5962171052632 }
        ]
      }
    ]
  });

  assert_rect_close(
    compute_spawn_area(map_1, 1400, 780, 30),
    { x: 0, y: 210.596, width: 116.349, height: 69.194 },
    'map_1 spawn'
  );

  const point_only = map_fixture({
    spawnPoints: [
      {
        id: 'spawn',
        label: 'Spawn 1',
        x: 100,
        y: 100,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'missing'
      }
    ],
    paths: [{ id: 'one_point', label: 'Path', waypoints: [{ x: 100, y: 100 }] }]
  });
  assert_rect_close(
    compute_spawn_area(point_only, 1400, 780, 30),
    { x: 70, y: 70, width: 60, height: 60 },
    'single-point path fallback'
  );

  const edge_point = map_fixture({
    spawnPoints: [
      {
        id: 'spawn',
        label: 'Spawn 1',
        x: 1399,
        y: 779,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'missing'
      }
    ]
  });
  assert_rect_close(
    compute_spawn_area(edge_point, 1400, 780, 30),
    { x: 1369, y: 749, width: 31, height: 31 },
    'board-edge clamp'
  );

  assert.equal(
    compute_spawn_area(map_fixture(), 1400, 780, 30),
    null,
    'missing spawn must return null'
  );
  assert.equal(
    compute_destination_area(map_fixture(), 1400, 780, 30),
    null,
    'missing end point must return null'
  );
  assert.equal(
    compute_spawn_area(map_10, 0, 780, 30),
    null,
    'invalid board width must return null'
  );
  assert.equal(
    compute_spawn_area(map_10, 1400, 780, Number.NaN),
    null,
    'invalid padding must return null'
  );

  const multiple_spawns = map_fixture({
    spawnPoints: [
      {
        id: 'primary',
        label: 'Spawn 1',
        x: 100,
        y: 100,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'path'
      },
      {
        id: 'secondary',
        label: 'Spawn 2',
        x: 900,
        y: 700,
        intervalMs: 1000,
        initialDelayMs: 0,
        targetPathId: 'path'
      }
    ],
    paths: [
      {
        id: 'path',
        label: 'Path',
        waypoints: [
          { x: 100, y: 100 },
          { x: 140, y: 110 }
        ]
      }
    ]
  });
  assert_rect_close(
    compute_spawn_area(multiple_spawns, 1400, 780, 30),
    { x: 70, y: 70, width: 100, height: 70 },
    'multiple spawns use the primary spawn'
  );

  console.log('tour_areas_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
