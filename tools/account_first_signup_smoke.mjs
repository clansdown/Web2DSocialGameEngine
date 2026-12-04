#!/usr/bin/env node
/**
 * Account-first signup smoke test.
 *
 * Verifies the account can exist without a character, the 18+ support request
 * can be created before a character exists, and createCharacter then produces a
 * usable character with an initial player state.
 *
 * Usage: node tools/account_first_signup_smoke.mjs --port 3400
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
  console.error('ACCOUNT-FIRST SIGNUP SMOKE FAILED:', message);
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

const words1 = safe_words('safe_words_1.txt');
const words2 = safe_words('safe_words_2.txt');
const username = `account_first_${Date.now().toString(36)}`;
const password = 'account_first_pass_123';

const created = await post('createAccount', {
  username,
  password,
  language: 'en'
});
expect(!created.error, `createAccount: ${JSON.stringify(created)}`);
expect(created.session?.access_token, 'createAccount did not return a session token');
expect(Array.isArray(created.data?.characters) && created.data.characters.length === 0,
  'createAccount must return characters: []');
const account_token = created.session.access_token;

const pre_character_ticket = await post('createSupportTicket', {
  subject: 'Account-first smoke verification request',
  body: 'Please verify this account before character creation.',
  category: 'account'
}, {
  Authorization: `Bearer ${account_token}`
});
expect(!pre_character_ticket.error,
  `pre-character support ticket: ${JSON.stringify(pre_character_ticket)}`);
expect(pre_character_ticket.data?.ticket?.character_id === 0,
  'account-level ticket must have character_id 0');

const before_login = await post('login', { auth: { username, password } });
expect(!before_login.error, `login before character: ${JSON.stringify(before_login)}`);
expect(Array.isArray(before_login.data?.characters) && before_login.data.characters.length === 0,
  'login before character creation must return characters: []');
const token = before_login.session?.access_token;
expect(token, 'login before character did not return a session token');

const character_response = await post('createCharacter', {
  word1: words1[0],
  word2: words2[0],
  sex: 'male'
}, {
  Authorization: `Bearer ${token}`
});
expect(!character_response.error,
  `createCharacter: ${JSON.stringify(character_response)}`);
const character = character_response.data;
expect(character?.id > 0, 'createCharacter did not return a character id');
expect(character.safe_display_name, 'createCharacter did not return a safe display name');
expect(character.sex === 'male', 'createCharacter did not persist sex');

const after_login = await post('login', { auth: { username, password } });
expect(!after_login.error, `login after character: ${JSON.stringify(after_login)}`);
expect(after_login.data?.characters?.length === 1,
  'login after character creation must return exactly one character');
expect(after_login.data.characters[0].id === character.id,
  'login returned a different character');

const state = await post('getPlayerState', { character_id: character.id }, {
  Authorization: `Bearer ${after_login.session.access_token}`
});
expect(!state.error, `getPlayerState: ${JSON.stringify(state)}`);
expect(state.data?.game_phase === 'initial_mission',
  `expected initial_mission, got ${JSON.stringify(state.data?.game_phase)}`);

console.log('Account-first signup smoke PASSED');
