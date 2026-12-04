#!/usr/bin/env node
/**
 * REST session-contract smoke test.
 *
 * Verifies that access tokens live only in the optional envelope `session`
 * object on login/account creation/refresh, and that ordinary domain payloads
 * (especially map-shaped endpoints) never contain auth fields.
 *
 * Usage: node tools/api_contract_smoke.mjs --port 3399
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
  console.error('API CONTRACT SMOKE FAILED:', message);
  process.exit(2);
}

function expect(condition, message) {
  if (!condition) fail(message);
}

async function post_raw(path, body, headers = {}) {
  return await fetch(`${base}/api/${path}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', ...headers },
    body: JSON.stringify(body)
  });
}

async function post(path, body, headers = {}) {
  const response = await post_raw(path, body, headers);
  return await response.json();
}

function assert_clean_data(body, label) {
  expect(body && typeof body === 'object', `${label}: response is not an object`);
  expect(!Object.prototype.hasOwnProperty.call(body, 'token'),
    `${label}: top-level token must not exist`);
  expect(body.data && typeof body.data === 'object',
    `${label}: data object missing`);
  expect(!Object.prototype.hasOwnProperty.call(body.data, 'token'),
    `${label}: data.token must not exist`);
}

function assert_session(body, label) {
  expect(body.session && typeof body.session.access_token === 'string' &&
    body.session.access_token.length > 0,
  `${label}: session.access_token missing`);
}

const words1 = safe_words('safe_words_1.txt');
const words2 = safe_words('safe_words_2.txt');
const username = `contract_smoke_${Date.now().toString(36)}`;
const password = 'contract_smoke_pass_123';

const created = await post('createAccount', {
  username,
  password
});
expect(!created.error, `createAccount: ${JSON.stringify(created)}`);
assert_session(created, 'createAccount');
assert_clean_data(created, 'createAccount');
expect(Array.isArray(created.data.characters) && created.data.characters.length === 0,
  'createAccount must not create a character');

const created_token = created.session.access_token;
const character = await post('createCharacter', {
  word1: words1[0],
  word2: words2[0],
  sex: 'male'
}, {
  Authorization: `Bearer ${created_token}`
});
expect(!character.error, `createCharacter: ${JSON.stringify(character)}`);
const character_id = character.data?.id;
expect(character_id, 'createCharacter did not return a character');

const login_response = await post_raw('login', {
  auth: { username, password }
});
const login = await login_response.json();
expect(!login.error, `login: ${JSON.stringify(login)}`);
assert_session(login, 'login');
assert_clean_data(login, 'login');
const token = login.session.access_token;

const maps = await post('getMiniGameConfig', {}, {
  Authorization: `Bearer ${token}`
});
expect(!maps.error, `getMiniGameConfig: ${JSON.stringify(maps)}`);
assert_clean_data(maps, 'getMiniGameConfig');
expect(!Object.prototype.hasOwnProperty.call(maps, 'session'),
  'getMiniGameConfig: ordinary request must not return session');
const game_keys = Object.keys(maps.data).sort();
expect(
  game_keys.length === 2 && game_keys[0] === 'tower_defense' && game_keys[1] === 'weeding',
  `getMiniGameConfig: expected exactly tower_defense and weeding, got ${JSON.stringify(game_keys)}`
);

const state = await post('getPlayerState', { character_id }, {
  Authorization: `Bearer ${token}`
});
expect(!state.error, `getPlayerState: ${JSON.stringify(state)}`);
assert_clean_data(state, 'getPlayerState');
expect(!Object.prototype.hasOwnProperty.call(state, 'session'),
  'getPlayerState: ordinary request must not return session');

const set_cookie = login_response.headers.get('set-cookie') ?? '';
const refresh_match = set_cookie.match(/ravenest_refresh=([^;]+)/);
expect(refresh_match, 'login refresh cookie missing');
const refresh_response = await fetch(`${base}/api/auth/refresh`, {
  method: 'POST',
  headers: {
    'Content-Type': 'application/json',
    Cookie: `ravenest_refresh=${refresh_match[1]}`
  },
  body: '{}'
});
const refreshed = await refresh_response.json();
expect(refresh_response.status === 200,
  `refresh status=${refresh_response.status}: ${JSON.stringify(refreshed)}`);
assert_session(refreshed, 'refresh');
assert_clean_data(refreshed, 'refresh');

console.log('API contract smoke PASSED');
