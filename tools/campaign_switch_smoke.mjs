#!/usr/bin/env node
/**
 * Initial-campaign switching smoke test.
 *
 * `--prepare-content` writes the requested progression switch mode and turns
 * registration off in a temporary content root. The phase runners create
 * characters, earn a weeding progress row, start an active session, switch
 * campaigns, and verify progress/discard/repeatability behavior.
 *
 * Usage:
 *   node tools/campaign_switch_smoke.mjs --prepare-content --content DIR \
 *     --mode switch|abandon --repeatable true|false
 *   node tools/campaign_switch_smoke.mjs --port 3395 --phase switch|abandon
 *
 * The phase guard (`not_initial_mission`) remains a manual staff-console check:
 * reaching it through public player APIs requires completing nine intro levels.
 */
import { readFileSync, writeFileSync } from 'node:fs';
import { create_character_for_account } from './smoke_character.mjs';

const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;
const contentIdx = args.indexOf('--content');
const contentDir = contentIdx >= 0 ? args[contentIdx + 1] : null;
const modeIdx = args.indexOf('--mode');
const prepareMode = modeIdx >= 0 ? args[modeIdx + 1] : 'switch';
const repeatableIdx = args.indexOf('--repeatable');
const prepareRepeatable = repeatableIdx >= 0 ? args[repeatableIdx + 1] !== 'false' : true;
const phaseIdx = args.indexOf('--phase');
const phase = phaseIdx >= 0 ? args[phaseIdx + 1] : null;

function prepare_content() {
  if (!contentDir) throw new Error('--content is required with --prepare-content');
  if (prepareMode !== 'switch' && prepareMode !== 'abandon') {
    throw new Error(`invalid --mode: ${prepareMode}`);
  }

  const progressionPath = `${contentDir}/config/progression.json`;
  const progression = JSON.parse(readFileSync(progressionPath, 'utf8'));
  progression.intro_campaign_switch = {
    mode: prepareMode,
    repeatable: prepareRepeatable
  };
  writeFileSync(progressionPath, `${JSON.stringify(progression, null, 4)}\n`);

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

function assert(condition, message) {
  if (!condition) throw new Error(message);
}

async function create_character(tag, words1, words2) {
  const username = `switch_${tag}_${Date.now().toString(36)}`;
  const password = 'smoke_pass_123';
  const account = await post('createAccount', {
    username,
    password,
    adult: false,
    word1: words1[0],
    word2: words2[0]
  });
  if (!account.data && !account.token) {
    throw new Error(`createAccount failed: ${JSON.stringify(account)}`);
  }
  await create_character_for_account({
    base,
    token: account.session?.access_token,
    word1: words1[0],
    word2: words2[0],
    sex: 'male'
  });

  const login = await post('login', { auth: { username, password } });
  const token = login.session?.access_token;
  assert(token, `login failed: ${JSON.stringify(login)}`);
  const character = login.data?.characters?.[0];
  assert(character, `no characters: ${JSON.stringify(login)}`);

  return {
    auth: { username, token },
    character_id: character.id
  };
}

async function set_archetype(ctx, archetype) {
  const response = await post('setCharacterArchetype', {
    auth: ctx.auth,
    character_id: ctx.character_id,
    archetype
  });
  assert(!response.error, `setCharacterArchetype failed: ${JSON.stringify(response)}`);
}

async function get_state(ctx) {
  const response = await post('getPlayerState', {
    auth: ctx.auth,
    character_id: ctx.character_id
  });
  assert(!response.error && response.data, `getPlayerState failed: ${JSON.stringify(response)}`);
  return response.data;
}

async function switch_campaign(ctx, archetype) {
  return await post('switchInitialCampaign', {
    auth: ctx.auth,
    character_id: ctx.character_id,
    archetype
  });
}

async function start_weeding(ctx) {
  const response = await post('weedingStart', {
    auth: ctx.auth,
    character_id: ctx.character_id,
    level_id: 1
  });
  assert(!response.error && response.data, `weedingStart failed: ${JSON.stringify(response)}`);
  return response.data;
}

async function forfeit_weeding(ctx, sessionId) {
  const response = await post('weedingTurn', {
    auth: ctx.auth,
    character_id: ctx.character_id,
    session_id: sessionId,
    action_type: 'forfeit'
  });
  assert(!response.error, `weeding forfeit failed: ${JSON.stringify(response)}`);
  return response.data;
}

function weeding_progress(state) {
  return (state.progress ?? []).find((row) => row.mini_game === 'weeding' && row.level_id === 1);
}

async function run_switch_phase(words1, words2) {
  const ctx = await create_character('switch', words1, words2);
  await set_archetype(ctx, 'assarter');

  const duplicate = await post('setCharacterArchetype', {
    auth: ctx.auth,
    character_id: ctx.character_id,
    archetype: 'wolf_warden'
  });
  assert(
    duplicate.error === 'archetype_already_set',
    `expected archetype_already_set, got ${JSON.stringify(duplicate)}`
  );

  const sameTarget = await switch_campaign(ctx, 'assarter');
  assert(!sameTarget.error, `same-target switch failed: ${JSON.stringify(sameTarget)}`);
  assert(sameTarget.data?.switched === false, `same-target switch should be a no-op: ${JSON.stringify(sameTarget)}`);
  assert(
    sameTarget.data?.switch_count === 0,
    `same-target switch must not increment switch_count: ${JSON.stringify(sameTarget)}`
  );

  const firstSession = await start_weeding(ctx);
  await forfeit_weeding(ctx, firstSession.session_id);
  let state = await get_state(ctx);
  const progressBefore = weeding_progress(state);
  assert(progressBefore, `weeding progress missing after forfeit: ${JSON.stringify(state.progress)}`);
  const timesPlayedBefore = progressBefore.times_played;

  const activeSession = await start_weeding(ctx);

  const moved = await switch_campaign(ctx, 'wolf_warden');
  assert(!moved.error, `switch to wolf_warden failed: ${JSON.stringify(moved)}`);
  assert(moved.data?.switched === true, `switch should succeed: ${JSON.stringify(moved)}`);
  assert(moved.data?.progress_reset === false, `switch mode must preserve progress: ${JSON.stringify(moved)}`);
  assert(moved.data?.discarded_sessions >= 1, `active session was not discarded: ${JSON.stringify(moved)}`);

  state = await get_state(ctx);
  assert(state.current_mini_game === null, `current_mini_game not cleared: ${JSON.stringify(state)}`);
  const progressAfter = weeding_progress(state);
  assert(progressAfter, `weeding progress was lost in switch mode: ${JSON.stringify(state.progress)}`);
  assert(
    progressAfter.times_played === timesPlayedBefore,
    `discarded session changed times_played: ${timesPlayedBefore} -> ${progressAfter.times_played}`
  );
  assert(state.campaign_switch?.can_switch === true, `repeatable switch should remain available: ${JSON.stringify(state.campaign_switch)}`);

  const newSession = await start_weeding(ctx);
  assert(
    newSession.session_id !== activeSession.session_id,
    `abandoned session resumed instead of starting new: ${activeSession.session_id}`
  );

  const back = await switch_campaign(ctx, 'assarter');
  assert(!back.error && back.data?.switched === true, `switch back failed: ${JSON.stringify(back)}`);
  state = await get_state(ctx);
  assert(weeding_progress(state), `target progress was lost after switching back: ${JSON.stringify(state.progress)}`);
}

async function run_abandon_target_progress(words1, words2) {
  const ctx = await create_character('abandon_target', words1, words2);
  await set_archetype(ctx, 'wolf_warden');

  // Create progress in the campaign we are about to switch *to*. Abandon mode
  // must delete only the leaving campaign's progress, never the target's.
  const targetSession = await start_weeding(ctx);
  await forfeit_weeding(ctx, targetSession.session_id);
  let state = await get_state(ctx);
  assert(
    weeding_progress(state),
    `target progress missing before abandon switch: ${JSON.stringify(state.progress)}`
  );

  const moved = await switch_campaign(ctx, 'assarter');
  assert(!moved.error, `target-progress abandon switch failed: ${JSON.stringify(moved)}`);
  assert(moved.data?.switched === true, `target-progress switch should succeed: ${JSON.stringify(moved)}`);
  assert(moved.data?.progress_reset === true, `abandon mode must report progress_reset: ${JSON.stringify(moved)}`);

  state = await get_state(ctx);
  assert(
    weeding_progress(state),
    `target progress was deleted in abandon mode: ${JSON.stringify(state.progress)}`
  );
}

async function run_abandon_phase(words1, words2) {
  const ctx = await create_character('abandon', words1, words2);
  await set_archetype(ctx, 'assarter');

  const firstSession = await start_weeding(ctx);
  await forfeit_weeding(ctx, firstSession.session_id);
  let state = await get_state(ctx);
  assert(weeding_progress(state), `weeding progress missing before abandon: ${JSON.stringify(state.progress)}`);

  const activeSession = await start_weeding(ctx);

  const moved = await switch_campaign(ctx, 'wolf_warden');
  assert(!moved.error, `abandon switch failed: ${JSON.stringify(moved)}`);
  assert(moved.data?.switched === true, `abandon switch should succeed: ${JSON.stringify(moved)}`);
  assert(moved.data?.progress_reset === true, `abandon mode must reset progress: ${JSON.stringify(moved)}`);
  assert(moved.data?.discarded_sessions >= 1, `active session was not discarded: ${JSON.stringify(moved)}`);

  state = await get_state(ctx);
  assert(state.current_mini_game === null, `current_mini_game not cleared: ${JSON.stringify(state)}`);
  assert(!weeding_progress(state), `source progress was not deleted: ${JSON.stringify(state.progress)}`);
  assert(state.campaign_switch?.can_switch === false, `one-shot switch should be exhausted: ${JSON.stringify(state.campaign_switch)}`);

  const second = await switch_campaign(ctx, 'assarter');
  assert(
    second.error === 'switch_already_used',
    `expected switch_already_used, got ${JSON.stringify(second)}`
  );

  // The abandoned session must not resume after the switch.
  const fresh = await start_weeding(ctx);
  assert(
    fresh.session_id !== activeSession.session_id,
    `abandoned session resumed: ${activeSession.session_id}`
  );

  await run_abandon_target_progress(words1, words2);
}

if (args.includes('--prepare-content')) {
  try {
    prepare_content();
    process.exit(0);
  } catch (e) {
    console.error(`campaign_switch_smoke prepare FAILED: ${e.message}`);
    process.exit(2);
  }
}

try {
  const words1 = await safe_words('safe_words_1.txt');
  const words2 = await safe_words('safe_words_2.txt');
  if (phase === 'switch') {
    await run_switch_phase(words1, words2);
  } else if (phase === 'abandon') {
    await run_abandon_phase(words1, words2);
  } else {
    throw new Error('--phase switch|abandon is required');
  }
  console.log(`campaign switch smoke phase '${phase}' passed`);
  process.exit(0);
} catch (e) {
  console.error(`campaign_switch_smoke FAILED: ${e.message}`);
  process.exit(2);
}
