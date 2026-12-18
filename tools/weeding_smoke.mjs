#!/usr/bin/env node
/**
 * Assarter/weeding smoke test.
 *
 * `--prepare-content` first asserts the shipped campaign policy (procedural
 * rocks are disabled for levels 1-7), then rewrites level 1 in a temporary
 * content root to a 5x4 board with one explicit rock and one explicit starting
 * plant. The normal run then verifies:
 *   getMiniGameConfig → generated board_options
 *   weedingStart → 5x4 board, explicit rock, explicit plant
 *   weedingStart again → resume keeps the same session/dimensions
 *   weedingTurn(forfeit) → clean completion
 *
 * Usage: node tools/weeding_smoke.mjs --port 3394
 */
import { readFileSync, writeFileSync } from 'node:fs';
import { create_character_for_account } from './smoke_character.mjs';

const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;
const contentIdx = args.indexOf('--content');
const contentDir = contentIdx >= 0 ? args[contentIdx + 1] : null;

// Deliberately non-default so the assertions prove the config block reaches the
// client rather than matching a hardcoded default.
const SMOKE_ROCK_IMAGE = 'smoke_rock.webp';
const SMOKE_ROCK_SPRITE = {
  render_width: 128,
  render_height: 160,
  overlap_x: 24,
  overlap_y: 40
};

function prepare_content() {
  if (!contentDir) throw new Error('--content is required with --prepare-content');
  const levelPath = `${contentDir}/config/weeding/wildlands_marche.json`;
  const data = JSON.parse(readFileSync(levelPath, 'utf8'));

  for (const levelId of ['1', '2', '3', '4', '5', '6', '7']) {
    const candidate = data?.levels?.[levelId];
    if (!candidate) throw new Error(`level ${levelId} not found in ${levelPath}`);
    if (candidate.rock_probability !== 0) {
      throw new Error(
        `level ${levelId} must set rock_probability 0, got ${candidate.rock_probability}`
      );
    }
    if (Array.isArray(candidate.rocks) && candidate.rocks.length > 0) {
      throw new Error(`level ${levelId} must not author rocks`);
    }
  }

  const level = data?.levels?.['1'];
  if (!level) throw new Error(`level 1 not found in ${levelPath}`);
  level.board = { grid_cols: 5, grid_rows: 4 };
  level.rocks = [{ x: 2, y: 1 }];
  level.initial_plants = [{ x: 0, y: 3, plant: 'bindweed' }];
  level.rock_probability = 0;
  writeFileSync(levelPath, `${JSON.stringify(data, null, 4)}\n`);

  const boardPath = `${contentDir}/config/weeding/board.json`;
  const board = JSON.parse(readFileSync(boardPath, 'utf8'));
  board.rock_image_file = SMOKE_ROCK_IMAGE;
  board.rock_sprite = { ...SMOKE_ROCK_SPRITE };
  writeFileSync(boardPath, `${JSON.stringify(board, null, 4)}\n`);

  const registrationPath = `${contentDir}/config/registration.json`;
  const registration = {
    mode: 'off',
    global_code: '',
    players_can_generate: false,
    player_daily_limit: 0,
    player_lifetime_limit: 0,
    create_account_rate_limit: {
      enabled: true,
      window_seconds: 3600,
      max_attempts_per_network: 300,
      ipv6_prefix_bits: 64,
      max_entries: 10000,
      prune_interval_seconds: 60
    }
  };
  writeFileSync(registrationPath, `${JSON.stringify(registration, null, 2)}\n`);
}

async function safe_words(file) {
  return readFileSync(new URL(`../game/config/${file}`, import.meta.url), 'utf8')
    .split('\n')
    .map((s) => s.trim())
    .filter(Boolean);
}

async function post(path, body) {
  const r = await fetch(`${base}/api/${path}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body)
  });
  return r.json();
}

function count_blocked_cells(board) {
  let blocked = 0;
  for (const row of board ?? []) {
    for (const cell of row ?? []) {
      if (cell?.is_blocked) blocked += 1;
    }
  }
  return blocked;
}

/**
 * Compares a `rock_sprite` payload field by field.
 *
 * The server serializes JSON objects in key order (`nlohmann::json` sorts
 * keys), so a whole-object `JSON.stringify` comparison would fail on ordering
 * rather than on values.
 */
function is_expected_rock_sprite(value) {
  return (
    value !== null &&
    typeof value === 'object' &&
    value.render_width === SMOKE_ROCK_SPRITE.render_width &&
    value.render_height === SMOKE_ROCK_SPRITE.render_height &&
    value.overlap_x === SMOKE_ROCK_SPRITE.overlap_x &&
    value.overlap_y === SMOKE_ROCK_SPRITE.overlap_y
  );
}

if (args.includes('--prepare-content')) {
  try {
    prepare_content();
    process.exit(0);
  } catch (e) {
    console.error(`weeding_smoke prepare FAILED: ${e.message}`);
    process.exit(2);
  }
}

try {
  const w1 = await safe_words('safe_words_1.txt');
  const w2 = await safe_words('safe_words_2.txt');
  const username = `weed_${Date.now().toString(36)}`;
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
    token: acct.session?.access_token,
    word1: w1[0],
    word2: w2[0],
    sex: 'male'
  });

  const login = await post('login', { auth: { username, password } });
  const token = login.session?.access_token;
  if (!token) throw new Error(`login failed: ${JSON.stringify(login)}`);
  const character = login.data?.characters?.[0];
  if (!character) throw new Error(`no characters: ${JSON.stringify(login)}`);
  const character_id = character.id;
  const auth = { username, token };

  const configs = await post('getMiniGameConfig', { auth, mini_game: 'weeding' });
  const board_options = configs.data?.weeding?.ongoing?.board_options ?? [];
  if (!Array.isArray(board_options) || board_options.length === 0) {
    throw new Error(`no generated board_options: ${JSON.stringify(configs)}`);
  }
  const has_5x4 = board_options.some(
    (option) => option.grid_cols === 5 && option.grid_rows === 4
  );
  if (!has_5x4) {
    throw new Error(`5x4 board option missing: ${JSON.stringify(board_options)}`);
  }

  const started = await post('weedingStart', {
    auth,
    character_id,
    level_id: 1
  });
  const state = started.data;
  if (!state) throw new Error(`weedingStart failed: ${JSON.stringify(started)}`);
  if (state.grid_cols !== 5 || state.grid_rows !== 4) {
    throw new Error(`expected 5x4, got ${state.grid_cols}x${state.grid_rows}`);
  }
  if ('grid_size' in state) {
    throw new Error(`legacy grid_size still present: ${JSON.stringify(state)}`);
  }
  if (!('rock_image_file' in state)) {
    throw new Error(`rock_image_file field missing: ${JSON.stringify(state)}`);
  }
  if (state.rock_image_file !== SMOKE_ROCK_IMAGE) {
    throw new Error(
      `rock_image_file not taken from config: ${JSON.stringify(state.rock_image_file)}`
    );
  }
  if (!is_expected_rock_sprite(state.rock_sprite)) {
    throw new Error(
      `rock_sprite not taken from config: ${JSON.stringify(state.rock_sprite)}`
    );
  }
  if (state.board?.length !== 4 || state.board[0]?.length !== 5) {
    throw new Error(`board dimensions do not match 5x4: ${JSON.stringify(state.board?.length)}`);
  }
  if (!state.board[1]?.[2]?.is_blocked) {
    throw new Error(`explicit rock missing at (2,1): ${JSON.stringify(state.board[1]?.[2])}`);
  }
  if (count_blocked_cells(state.board) !== 1) {
    throw new Error(
      `expected exactly the authored rock, got ${count_blocked_cells(state.board)} blocked cells`
    );
  }
  if (state.board[3]?.[0]?.plant_type !== 'bindweed') {
    throw new Error(`explicit plant missing at (0,3): ${JSON.stringify(state.board[3]?.[0])}`);
  }

  const resumed = await post('weedingStart', {
    auth,
    character_id,
    level_id: 1
  });
  if (resumed.data?.session_id !== state.session_id) {
    throw new Error(`resume created a new session: ${JSON.stringify(resumed)}`);
  }
  if (resumed.data?.grid_cols !== 5 || resumed.data?.grid_rows !== 4) {
    throw new Error(`resume changed dimensions: ${JSON.stringify(resumed.data)}`);
  }
  if (resumed.data?.message_id !== 'wd_session_resumed') {
    throw new Error(`resume message missing: ${JSON.stringify(resumed.data)}`);
  }
  if (resumed.data?.rock_image_file !== SMOKE_ROCK_IMAGE) {
    throw new Error(
      `resume dropped rock_image_file: ${JSON.stringify(resumed.data?.rock_image_file)}`
    );
  }
  if (!is_expected_rock_sprite(resumed.data?.rock_sprite)) {
    throw new Error(
      `resume dropped rock_sprite: ${JSON.stringify(resumed.data?.rock_sprite)}`
    );
  }

  const forfeited = await post('weedingTurn', {
    auth,
    character_id,
    session_id: state.session_id,
    action_type: 'forfeit'
  });
  if (!forfeited.data?.game_over) {
    throw new Error(`forfeit failed: ${JSON.stringify(forfeited)}`);
  }

  console.log(
    `weeding_smoke PASSED (options=${board_options.length} board=5x4 rock=(2,1) plant=(0,3))`
  );
} catch (e) {
  console.error(`weeding_smoke FAILED: ${e.message}`);
  process.exit(2);
}
