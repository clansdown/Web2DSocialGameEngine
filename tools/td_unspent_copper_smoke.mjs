#!/usr/bin/env node
/**
 * Tower Defense ongoing unspent-copper bonus smoke test.
 *
 * Exercises a real 20-round, difficulty-3 ongoing session:
 *   createAccount → login → createCharacter → tdRound custom kickoff →
 *   complete every wave → assert the unspent-copper breakdown, pool
 *   multiplier, total silver reward, and completion replay idempotency.
 *
 * Usage: node tools/td_unspent_copper_smoke.mjs --port 3396
 * (see tools/td_unspent_copper_smoke.sh for the server-harness wrapper)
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
  const username = `td_unspent_${Date.now().toString(36)}`;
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

  const total_rounds = 20;
  const difficulty = 3;
  const kickoff = await post('tdRound', {
    auth,
    character_id,
    mini_game: 'tower_defense',
    level_id: 0,
    rounds: total_rounds,
    difficulty
  });
  if (kickoff.error || !kickoff.data?.session_id) {
    throw new Error(`ongoing kickoff failed: ${JSON.stringify(kickoff)}`);
  }
  if (kickoff.data.difficulty !== difficulty) {
    throw new Error(`expected difficulty ${difficulty}, got ${kickoff.data.difficulty}`);
  }
  if (kickoff.data.total_rounds !== total_rounds) {
    throw new Error(`expected total_rounds ${total_rounds}, got ${kickoff.data.total_rounds}`);
  }

  let final_result = null;
  let last_request_id = null;
  for (let wave = 1; wave <= total_rounds + 2; wave++) {
    const request_id = `td-unspent-${wave}-${Date.now().toString(36)}`;
    const response = await post('tdRound', {
      auth,
      character_id,
      session_id: kickoff.data.session_id,
      request_id,
      lives_lost: 0,
      leaked_enemies: {},
      despawned_enemies: {},
      placements: []
    });
    if (response.error) {
      throw new Error(`wave ${wave} completion failed: ${JSON.stringify(response)}`);
    }
    if (response.data?.game_over) {
      final_result = response.data;
      last_request_id = request_id;
      break;
    }
    if (!response.data?.next_round) {
      throw new Error(`wave ${wave} did not advance or end: ${JSON.stringify(response)}`);
    }
  }
  if (!final_result) {
    throw new Error('ongoing game never ended');
  }
  if (!final_result.won || !final_result.completed) {
    throw new Error(`expected a won/completed ongoing game: ${JSON.stringify(final_result)}`);
  }

  const final_gold = final_result.gold;
  const breakdown = final_result.unspent_copper_bonus;
  if (!breakdown || typeof breakdown !== 'object') {
    throw new Error(`missing unspent_copper_bonus breakdown: ${JSON.stringify(final_result)}`);
  }
  const expected_rate = 200; // difficulty 3 = hard
  const expected_raw_bonus = Math.floor(final_gold / expected_rate);
  if (breakdown.unspent_copper !== final_gold) {
    throw new Error(`unspent_copper mismatch: ${JSON.stringify(breakdown)} gold=${final_gold}`);
  }
  if (breakdown.copper_per_penny !== expected_rate) {
    throw new Error(`copper_per_penny mismatch: ${JSON.stringify(breakdown)}`);
  }
  if (breakdown.base_bonus_pence !== expected_raw_bonus) {
    throw new Error(`base_bonus_pence mismatch: ${JSON.stringify(breakdown)}`);
  }
  if (breakdown.pool_multiplier !== 1) {
    throw new Error(`expected first-game full pool multiplier 1, got ${JSON.stringify(breakdown)}`);
  }
  if (breakdown.bonus_pence !== expected_raw_bonus) {
    throw new Error(`bonus_pence mismatch: ${JSON.stringify(breakdown)}`);
  }
  if (expected_raw_bonus <= 0) {
    throw new Error(`expected a positive unspent-copper bonus, gold=${final_gold}`);
  }

  const base_reward_pence = 5 + (difficulty - 1); // size 20 base + difficulty coefficient
  const expected_total = base_reward_pence + expected_raw_bonus;
  if (final_result.rewards?.silver_pence !== expected_total) {
    throw new Error(
      `expected rewards.silver_pence=${expected_total}, got ${JSON.stringify(final_result.rewards)}`
    );
  }
  if (typeof final_result.silver_formatted !== 'string' || final_result.silver_formatted.length === 0) {
    throw new Error(`missing silver_formatted: ${JSON.stringify(final_result)}`);
  }

  // Replaying the final completion must return the stored response unchanged.
  const replay = await post('tdRound', {
    auth,
    character_id,
    session_id: kickoff.data.session_id,
    request_id: last_request_id,
    lives_lost: 0,
    leaked_enemies: {},
    despawned_enemies: {},
    placements: []
  });
  if (replay.error) {
    throw new Error(`final replay failed: ${JSON.stringify(replay)}`);
  }
  if (JSON.stringify(replay.data) !== JSON.stringify(final_result)) {
    throw new Error(
      `final replay did not return the stored response: ${JSON.stringify({
        first: final_result,
        replay: replay.data
      })}`
    );
  }

  console.log('td_unspent_copper_smoke: ok');
} catch (error) {
  console.error(error instanceof Error ? error.stack : String(error));
  process.exit(1);
}
