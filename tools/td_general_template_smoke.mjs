#!/usr/bin/env node
/**
 * Tower Defense general-template fallback smoke test.
 *
 * Exercises a real Great Wolf Marche session:
 *   createAccount → login → createCharacter → set baron_track →
 *   tdRound kickoff level 10 → assert general-template waves / 10 rounds /
 *   120 starting copper → advance, resume, then complete all 10 waves →
 *   assert zero Great Wolf reward overrides.
 *
 * Usage: node tools/td_general_template_smoke.mjs --port 3395
 * (see tools/td_general_template_smoke.sh for the server-harness wrapper)
 */
import { execFileSync } from 'node:child_process';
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

function run_sql(sql) {
  const db_url = process.env.RAVENEST_GAME_DB_URL;
  if (!db_url) {
    throw new Error('RAVENEST_GAME_DB_URL is required for td_general_template_smoke');
  }
  execFileSync('psql', [db_url, '-v', 'ON_ERROR_STOP=1', '-c', sql], {
    encoding: 'utf8',
    stdio: ['ignore', 'pipe', 'pipe']
  });
}

function assert_template_enemies(schedule, allowed_enemy_ids, label) {
  if (!Array.isArray(schedule) || schedule.length === 0) {
    throw new Error(`${label}: expected a non-empty spawn_schedule`);
  }
  for (const entry of schedule) {
    if (!allowed_enemy_ids.has(entry.enemy_id)) {
      throw new Error(
        `${label}: unexpected enemy_id '${entry.enemy_id}' in general-template wave`
      );
    }
  }
}

try {
  const w1 = safe_words('safe_words_1.txt');
  const w2 = safe_words('safe_words_2.txt');
  const username = `td_general_${Date.now().toString(36)}`;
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

  run_sql(
    `UPDATE player_game_state SET game_phase = 'baron_track', base_unlocked = 1 ` +
      `WHERE character_id = ${character_id}; ` +
      `DELETE FROM mini_game_progress ` +
      `WHERE character_id = ${character_id} AND mini_game = 'tower_defense'; ` +
      `INSERT INTO mini_game_progress ` +
      `(character_id, mini_game, level_id, completed, best_score, times_played, last_played) ` +
      `SELECT ${character_id}, 'tower_defense', g, 1, 0, 1, ` +
      `extract(epoch from now())::bigint FROM generate_series(1, 9) AS g;`
  );

  const kickoff = await post('tdRound', {
    auth,
    character_id,
    mini_game: 'tower_defense',
    level_id: 10
  });
  if (kickoff.error || !kickoff.data?.session_id) {
    throw new Error(`kickoff failed: ${JSON.stringify(kickoff)}`);
  }
  const session_id = kickoff.data.session_id;
  if (kickoff.data.level_id !== 10) {
    throw new Error(`expected level 10, got ${kickoff.data.level_id}`);
  }
  if (kickoff.data.total_rounds !== 10) {
    throw new Error(`expected total_rounds=10, got ${kickoff.data.total_rounds}`);
  }
  if (kickoff.data.gold !== 120) {
    throw new Error(`expected starting gold 120, got ${kickoff.data.gold}`);
  }
  if (kickoff.data.difficulty !== 1) {
    throw new Error(`expected difficulty 1, got ${kickoff.data.difficulty}`);
  }
  if (kickoff.data.display_name_key !== 'campaign_great_wolf_marche') {
    throw new Error(
      `expected display_name_key campaign_great_wolf_marche, got ${kickoff.data.display_name_key}`
    );
  }
  assert_template_enemies(
    kickoff.data.spawn_schedule,
    new Set(['dire_rat', 'wolf', 'great_wolf']),
    'wave 1'
  );
  const expected_piece_order = [
    'swordsman',
    'shortbow_archer',
    'longbow_archer',
    'single_archer_tower',
    'alchemist',
    'three_archer_tower',
    'ballista'
  ];
  if (
    JSON.stringify(kickoff.data.piece_order) !== JSON.stringify(expected_piece_order)
  ) {
    throw new Error(
      `expected piece_order ${JSON.stringify(expected_piece_order)}, got ${JSON.stringify(kickoff.data.piece_order)}`
    );
  }

  let final_result = null;
  for (let wave = 1; wave <= 10; wave++) {
    const request_id = `td-general-${Date.now().toString(36)}-${wave}`;
    const completion = await post('tdRound', {
      auth,
      character_id,
      session_id,
      request_id,
      lives_lost: 0,
      leaked_enemies: {},
      placements: []
    });
    if (completion.error) {
      throw new Error(`wave ${wave} completion failed: ${JSON.stringify(completion)}`);
    }
    if (completion.data.total_rounds !== 10) {
      throw new Error(
        `wave ${wave}: total_rounds changed to ${completion.data.total_rounds}`
      );
    }

    if (wave < 10) {
      if (!completion.data.next_round) {
        throw new Error(`wave ${wave}: expected next_round=true`);
      }
      if (completion.data.round_number !== wave + 1) {
        throw new Error(
          `wave ${wave}: expected round_number=${wave + 1}, got ${completion.data.round_number}`
        );
      }
      if (wave === 1) {
        assert_template_enemies(
          completion.data.spawn_schedule,
          new Set(['dire_rat', 'wolf', 'great_wolf', 'boar']),
          'wave 2'
        );
        const resumed = await post('tdRound', {
          auth,
          character_id,
          mini_game: 'tower_defense',
          level_id: 10
        });
        if (resumed.error || !resumed.data?.resumed) {
          throw new Error(`resume failed: ${JSON.stringify(resumed)}`);
        }
        if (
          resumed.data.total_rounds !== 10 ||
          resumed.data.round_number !== 2
        ) {
          throw new Error(
            `resume mismatch: ${JSON.stringify({
              total_rounds: resumed.data.total_rounds,
              round_number: resumed.data.round_number
            })}`
          );
        }
        if (
          JSON.stringify(resumed.data.piece_order) !==
          JSON.stringify(expected_piece_order)
        ) {
          throw new Error(
            `resume piece_order mismatch: ${JSON.stringify(resumed.data.piece_order)}`
          );
        }
      }
    } else {
      if (!completion.data.game_over || !completion.data.won) {
        throw new Error(`final wave did not end in a win: ${JSON.stringify(completion.data)}`);
      }
      final_result = completion.data;
    }
  }

  if (!final_result) {
    throw new Error('missing final completion result');
  }
  const rewards = final_result.rewards ?? {};
  for (const [resource, amount] of Object.entries(rewards)) {
    if (typeof amount === 'number' && amount > 0) {
      throw new Error(
        `expected zero Great Wolf reward override, got ${resource}=${amount}`
      );
    }
  }
  if (final_result.unspent_copper_bonus !== undefined) {
    throw new Error(
      `expected no unspent_copper_bonus on Great Wolf Marche, got ${JSON.stringify(final_result.unspent_copper_bonus)}`
    );
  }

  console.log('td_general_template_smoke: ok');
} catch (error) {
  console.error(error instanceof Error ? error.stack : String(error));
  process.exit(1);
}
