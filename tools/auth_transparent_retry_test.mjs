#!/usr/bin/env node
/**
 * Mocked-fetch regression tests for transparent auth refresh on migrated
 * authenticated REST helpers.
 *
 * Bundles `client/src/lib/api.ts` with the client's esbuild and verifies that
 * an expired access token refreshes once and retries, concurrent requests
 * share one refresh, domain errors pass through as ApiDomainError, missing
 * tokens refresh from the cookie, invalid refresh cookies end the session, and
 * Reeve actions preserve server error codes.
 *
 * Run from the repository root:
 *
 *   node tools/auth_transparent_retry_test.mjs
 */

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const esbuild = path.join(repo_root, 'client', 'node_modules', '.bin', 'esbuild');
const api_source = path.join(repo_root, 'client', 'src', 'lib', 'api.ts');
const auth_source = path.join(repo_root, 'client', 'src', 'lib', 'auth.ts');
const reeve_source = path.join(repo_root, 'client', 'src', 'lib', 'reeve_actions.ts');

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
for (const source of [api_source, auth_source, reeve_source]) {
  if (!existsSync(source)) {
    console.error(`required source not found at ${source}`);
    process.exit(2);
  }
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'auth-transparent-'));
const entry_path = path.join(work_dir, 'entry.ts');
const bundle_path = path.join(work_dir, 'bundle.mjs');

function json_response(status, payload) {
  return new Response(JSON.stringify(payload), {
    status,
    headers: { 'Content-Type': 'application/json' }
  });
}

try {
  writeFileSync(
    entry_path,
    [
      `import * as api from ${JSON.stringify(api_source)};`,
      `import * as auth from ${JSON.stringify(auth_source)};`,
      `import { execute_reeve_action } from ${JSON.stringify(reeve_source)};`,
      'export { api, auth, execute_reeve_action };'
    ].join('\n')
  );

  const build = spawnSync(
    esbuild,
    [
      entry_path,
      '--bundle',
      '--format=esm',
      '--platform=node',
      '--define:import.meta.env.VITE_API_BASE_URL=""',
      '--define:import.meta.env.VITE_ASSETS_BASE_URL=""',
      '--define:import.meta.env.VITE_WS_BASE_URL=""',
      `--outfile=${bundle_path}`
    ],
    { encoding: 'utf8' }
  );
  if (build.status !== 0) {
    console.error(build.stderr || build.stdout);
    process.exit(2);
  }

  const { api, auth, execute_reeve_action } = await import(pathToFileURL(bundle_path).href);
  // Silence expected [auth]/[request] diagnostic logs during assertions.
  console.debug = () => {};
  console.warn = () => {};
  console.log = () => {};
  console.error = () => {};
  const report = (...args) => process.stdout.write(`${args.join(' ')}\n`);

  let calls = [];
  let refresh_calls = 0;
  let refresh_handler = null;
  let handler = null;

  globalThis.fetch = async (url, init = {}) => {
    const request_body = init.body ? JSON.parse(init.body) : null;
    calls.push({ url, method: init.method, headers: init.headers, body: request_body });
    if (url.endsWith('/api/auth/refresh')) {
      refresh_calls += 1;
      return refresh_handler();
    }
    return handler(url, init);
  };

  function reset(auth_snapshot = {}) {
    calls = [];
    refresh_calls = 0;
    auth.setSessionToken('expired_token');
    auth.setStoredUsername('tester');
    handler = null;
    refresh_handler = null;
    return auth_snapshot;
  }

  // 1. Expired token refreshes once and retries the exact helper request.
  reset();
  refresh_handler = () => {
    assert.equal(auth.getSessionToken(), 'expired_token');
    return json_response(200, {
      status: 'ok',
      data: { user_id: 1, username: 'tester', adult: true, characters: [] },
      session: { access_token: 'fresh_token' }
    });
  };
  handler = (url, init) => {
    if (init.headers.Authorization === 'Bearer expired_token') {
      return json_response(401, {
        status: 'ok',
        data: {},
        error: 'token_invalid',
        needs_auth: true
      });
    }
    assert.equal(init.headers.Authorization, 'Bearer fresh_token');
    return json_response(200, {
      status: 'ok',
      data: { game_phase: 'baron_track', honor_name: 'Pemberly' }
    });
  };
  const start_result = await api.startBaronTrackRequest(42, 'stormhold', 'Pemberly');
  assert.deepEqual(start_result, { game_phase: 'baron_track', honor_name: 'Pemberly' });
  assert.equal(refresh_calls, 1);
  assert.equal(calls.filter((call) => call.url.endsWith('/api/startBaronTrack')).length, 2);

  // 2. Concurrent expired-token requests share a single refresh.
  reset();
  refresh_handler = () => json_response(200, {
    status: 'ok',
    data: { user_id: 1, username: 'tester', adult: true, characters: [] },
    session: { access_token: 'fresh_concurrent' }
  });
  handler = (url, init) => {
    if (init.headers.Authorization === 'Bearer expired_token') {
      return json_response(401, {
        status: 'ok',
        data: {},
        error: 'token_invalid',
        needs_auth: true
      });
    }
    assert.equal(init.headers.Authorization, 'Bearer fresh_concurrent');
    if (url.endsWith('/api/getSafeContent')) {
      return json_response(200, {
        status: 'ok',
        data: { is_adult: true, messages: [], barony_names: [], barony_tags: [], reactions: [], gifs: [], ban_reasons: [] }
      });
    }
    if (url.endsWith('/api/getLetters')) {
      return json_response(200, { status: 'ok', data: { letters: [] } });
    }
    throw new Error(`unexpected url ${url}`);
  };
  const [safe_content, letters] = await Promise.all([
    api.getSafeContentRequest(),
    api.getLettersRequest(42)
  ]);
  assert.deepEqual(safe_content.barony_names, []);
  assert.deepEqual(letters, []);
  assert.equal(refresh_calls, 1);

  // 3. Domain errors do not trigger refresh and preserve error_code.
  reset();
  auth.setSessionToken('valid_token');
  refresh_calls = 0;
  refresh_handler = () => {
    throw new Error('refresh must not be called for domain errors');
  };
  handler = () => json_response(200, {
    status: 'ok',
    data: {},
    error: 'Honor name already exists',
    error_code: 'honor_name_exists'
  });
  await assert.rejects(
    () => api.startBaronTrackRequest(42, 'stormhold', 'Pemberly'),
    (error) => {
      assert.equal(error.name, 'ApiDomainError');
      assert.equal(error.message, 'Honor name already exists');
      assert.equal(error.error_code, 'honor_name_exists');
      return true;
    }
  );
  assert.equal(refresh_calls, 0);

  // 4. Missing in-memory token refreshes from the cookie before sending.
  reset();
  auth.setSessionToken(null);
  refresh_handler = () => json_response(200, {
    status: 'ok',
    data: { user_id: 1, username: 'tester', adult: true, characters: [] },
    session: { access_token: 'from_cookie' }
  });
  handler = (url, init) => {
    assert.equal(url.endsWith('/api/getSafeContent'), true);
    assert.equal(init.headers.Authorization, 'Bearer from_cookie');
    return json_response(200, {
      status: 'ok',
      data: { is_adult: true, messages: [], barony_names: [], barony_tags: [], reactions: [], gifs: [], ban_reasons: [] }
    });
  };
  await api.getSafeContentRequest();
  assert.equal(refresh_calls, 1);

  // 5. Invalid refresh cookie clears the session and throws SessionExpiredError.
  reset();
  refresh_handler = () => json_response(401, {
    status: 'ok',
    data: {},
    error: 'invalid_refresh_token'
  });
  handler = () => json_response(401, {
    status: 'ok',
    data: {},
    error: 'token_invalid',
    needs_auth: true
  });
  await assert.rejects(
    () => api.getSafeContentRequest(),
    (error) => {
      assert.equal(error.name, 'SessionExpiredError');
      return true;
    }
  );
  assert.equal(auth.getSessionToken(), null);
  assert.equal(refresh_calls, 1);
  assert.equal(calls.filter((call) => call.url.endsWith('/api/getSafeContent')).length, 1);

  // 6. A 401 with a non-JSON body still refreshes via HTTP status.
  reset();
  refresh_handler = () => json_response(200, {
    status: 'ok',
    data: { user_id: 1, username: 'tester', adult: true, characters: [] },
    session: { access_token: 'fresh_after_empty' }
  });
  let empty_401_sent = false;
  handler = (url, init) => {
    if (!empty_401_sent) {
      empty_401_sent = true;
      assert.equal(init.headers.Authorization, 'Bearer expired_token');
      return new Response('', { status: 401 });
    }
    assert.equal(init.headers.Authorization, 'Bearer fresh_after_empty');
    return json_response(200, {
      status: 'ok',
      data: { is_adult: true, messages: [], barony_names: [], barony_tags: [], reactions: [], gifs: [], ban_reasons: [] }
    });
  };
  await api.getSafeContentRequest();
  assert.equal(refresh_calls, 1);
  assert.equal(calls.filter((call) => call.url.endsWith('/api/getSafeContent')).length, 2);

  // 7. Reeve actions preserve server error codes through ApiDomainError.
  reset();
  auth.setSessionToken('valid_token');
  refresh_calls = 0;
  handler = () => json_response(200, {
    status: 'ok',
    data: {},
    error: 'Not enough gold',
    error_code: 'insufficient_gold'
  });
  const reeve_result = await execute_reeve_action(
    { kind: 'build', building_type: 'road', x: 0, y: 0 },
    7,
    42
  );
  assert.equal(reeve_result.ok, false);
  assert.equal(reeve_result.error_code, 'insufficient_gold');
  assert.equal(reeve_result.error, 'Not enough gold');
  assert.equal(refresh_calls, 0);

  report('auth_transparent_retry_test: ok');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
