#!/usr/bin/env node
/**
 * Tower Defense completion idempotency smoke test.
 *
 * Exercises a real TD session:
 *   createAccount → login → createCharacter → tdRound kickoff →
 *   tdRound completion(request_id) → replay completion(request_id) →
 *   resume kickoff
 * and asserts the replay returns the stored response without advancing twice.
 *
 * Usage: node tools/td_idempotency_smoke.mjs --port 3394
 * (see tools/td_idempotency_smoke.sh for the server-harness wrapper)
 */
import { readFileSync } from 'node:fs';
import { create_character_for_account } from './smoke_character.mjs';

const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;

function safe_words(file) {
  return readFileSync(new URL(`../game/config/${file}`, import.meta.url), 'utf8')
    .split('\n')
    .map((s) => s.trim())
    .filter(Boolean);
}

async function post(path, body) {
  const response = await fetch(`${base}/api/${path}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body)
  });
  return response.json();
}

try {
  const w1 = safe_words('safe_words_1.txt');
  const w2 = safe_words('safe_words_2.txt');
  const username = `td_idem_${Date.now().toString(36)}`;
  const password = 'smoke_pass_123';

  const acct = await post('createAccount', {
    username,
    password,
    adult: false,
    word1: w1[0],
    word2: w2[0]
  });
  if (!acct.session?.access_token) {
    throw new Error(`createAccount failed: ${JSON.stringify(acct)}`);
  }

  await create_character_for_account({
    base,
    token: acct.session.access_token,
    word1: w1[0],
    word2: w2[0],
    sex: 'male'
  });

  const login = await post('login', { auth: { username, password } });
  const token = login.session?.access_token;
  const character = login.data?.characters?.[0];
  if (!token || !character) {
    throw new Error(`login failed: ${JSON.stringify(login)}`);
  }
  const auth = { username, token };
  const character_id = character.id;

  const kickoff = await post('tdRound', {
    auth,
    character_id,
    mini_game: 'tower_defense',
    level_id: 1
  });
  if (kickoff.error || !kickoff.data?.session_id) {
    throw new Error(`kickoff failed: ${JSON.stringify(kickoff)}`);
  }
  const session_id = kickoff.data.session_id;
  if (!kickoff.data.map_metadata || !Array.isArray(kickoff.data.map_metadata.paths)) {
    throw new Error(`kickoff map missing: ${JSON.stringify(kickoff.data.map_metadata)}`);
  }

  const request_id = `td-advance-smoke-${Date.now().toString(36)}`;
  const completion_body = {
    auth,
    character_id,
    session_id,
    request_id,
    lives_lost: 0,
    leaked_enemies: {},
    placements: []
  };

  const first = await post('tdRound', completion_body);
  if (first.error || !first.data?.next_round) {
    throw new Error(`first completion failed: ${JSON.stringify(first)}`);
  }

  const replay = await post('tdRound', completion_body);
  if (replay.error) {
    throw new Error(`replay failed: ${JSON.stringify(replay)}`);
  }
  if (JSON.stringify(first.data) !== JSON.stringify(replay.data)) {
    throw new Error(
      `replay did not return the stored response: ${JSON.stringify({
        first: first.data,
        replay: replay.data
      })}`
    );
  }

  const resumed = await post('tdRound', {
    auth,
    character_id,
    mini_game: 'tower_defense',
    level_id: 1
  });
  if (resumed.error || !resumed.data?.resumed) {
    throw new Error(`resume failed: ${JSON.stringify(resumed)}`);
  }
  const expected_round = first.data.round_number;
  if (resumed.data.round_number !== expected_round) {
    throw new Error(
      `wave advanced twice: first=${first.data.round_number} resumed=${resumed.data.round_number}`
    );
  }
  if (!resumed.data.map_metadata || !Array.isArray(resumed.data.map_metadata.paths)) {
    throw new Error(`resume map missing: ${JSON.stringify(resumed.data.map_metadata)}`);
  }

  console.log('td_idempotency_smoke: ok');
} catch (error) {
  console.error(error instanceof Error ? error.stack : String(error));
  process.exit(1);
}
