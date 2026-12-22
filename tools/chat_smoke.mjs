#!/usr/bin/env node
/**
 * Chat smoke test — end-to-end verification of the chat subsystem.
 *
 * Exercises, against a running server:
 *   createAccount ×2 → login ×2 → openDirectChat → send → poll → getMessages →
 *   edit → delete (tombstone) → markRead → push preferences → Web Push
 *   endpoint rejection → subscribe → async test ping → async delivery latency
 *   → retry → 410 prune → unsubscribe → account-level dedupe/mute → reaction
 *   → bookmark → friends
 *   (request/accept) → groups (create/invite/accept/leave) → moderation (ban) →
 *   block/unblock → wildlands (send/poll).
 *
 * Success payloads are wrapped as `{ status, data: {...} }`; errors carry a
 * top-level `error`. Usage: node tools/chat_smoke.mjs --port 3393
 * (see tools/chat_smoke.sh for the server-harness wrapper)
 */
import { readFileSync } from 'node:fs';
import http from 'node:http';
import { createECDH, randomBytes } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { create_character_for_account } from './smoke_character.mjs';

const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;

// Mock Web Push service. The server encrypts and POSTs; the test only needs to
// observe that a request arrived and carried the expected VAPID/encoding
// headers. It never decrypts the payload. Query parameters make retry, delay,
// and stale-subscription paths deterministic:
//   ?delay_ms=1000&status=500&status_after=1&gone_after=1
const push_requests = [];
const push_attempts = new Map();
const push_server = http.createServer((req, res) => {
  const chunks = [];
  req.on('error', () => {
    /* client aborted; no notification to assert */
  });
  req.on('data', (chunk) => chunks.push(chunk));
  req.on('end', () => {
    const request_url = new URL(req.url || '/', 'http://127.0.0.1');
    const delay_ms = Math.max(
      0,
      parseInt(request_url.searchParams.get('delay_ms') || '0', 10) || 0
    );
    const after = Math.max(
      0,
      parseInt(request_url.searchParams.get('status_after') || '0', 10) || 0
    );
    const key = request_url.pathname + request_url.search;
    const attempt = (push_attempts.get(key) || 0) + 1;
    push_attempts.set(key, attempt);

    let status = parseInt(request_url.searchParams.get('status') || '201', 10);
    if (!Number.isFinite(status)) status = 201;
    if (attempt <= after) status = 201;
    const gone_after = Math.max(
      0,
      parseInt(request_url.searchParams.get('gone_after') || '0', 10) || 0
    );
    if (gone_after > 0 && attempt > gone_after) status = 410;

    push_requests.push({
      path: key,
      headers: req.headers,
      body: Buffer.concat(chunks),
      status
    });

    const respond = () => {
      res.writeHead(status, { 'Content-Type': 'text/plain' });
      res.end(status >= 200 && status < 300 ? 'ok' : 'error');
    };
    if (delay_ms > 0) {
      setTimeout(respond, delay_ms);
    } else {
      respond();
    }
  });
});
await new Promise((resolve, reject) => {
  push_server.once('error', reject);
  push_server.listen(0, '127.0.0.1', resolve);
});
const push_port = push_server.address().port;

function b64url(value) {
  return value.toString('base64').replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/g, '');
}

function make_push_subscription() {
  const ecdh = createECDH('prime256v1');
  ecdh.generateKeys();
  return {
    p256dh: b64url(ecdh.getPublicKey()),
    auth: b64url(randomBytes(16))
  };
}

function wait_ms(milliseconds) {
  return new Promise((resolve) => setTimeout(resolve, milliseconds));
}

/**
 * Counts mock requests for one endpoint path (pathname + query).
 *
 * @param {string} path Endpoint path.
 * @returns {number} Matching request count.
 */
function push_count_for(path) {
  return push_requests.filter((request) => request.path === path).length;
}

/**
 * Waits for one endpoint path's request count. A zero expectation polls until
 * the quiet deadline and returns early on an unexpected request.
 *
 * @param {string} path Endpoint path.
 * @param {number} expected Expected matching count.
 * @param {number} timeout_ms Wait/quiet window.
 * @returns {Promise<number>} Final matching count.
 */
async function wait_for_push_count_for(path, expected, timeout_ms) {
  const deadline = Date.now() + timeout_ms;
  if (expected === 0) {
    while (Date.now() < deadline) {
      const count = push_count_for(path);
      if (count > 0) return count;
      await wait_ms(25);
    }
    return 0;
  }
  while (Date.now() < deadline) {
    const count = push_count_for(path);
    if (count >= expected) {
      // Let any duplicate delivery land before the caller's exact-count
      // assertion. This is what distinguishes one account push from two
      // per-character pushes.
      await wait_ms(350);
      return push_count_for(path);
    }
    await wait_ms(25);
  }
  return push_count_for(path);
}

async function close_push_server() {
  await new Promise((resolve) => push_server.close(resolve));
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

function data(response) {
  return response && typeof response.data === 'object' && response.data !== null
    ? response.data
    : {};
}

const out = [];
function log(...parts) {
  out.push(parts.join(' '));
}
function fail(msg) {
  console.error('CHAT SMOKE FAILED:', msg);
  console.error(out.join('\n'));
  process.exit(1);
}
function expect(cond, msg) {
  if (!cond) fail(msg);
}

// The server rate-limits sends to 1/s per account; pace message sends so the
// smoke flow is not mistaken for flooding.
async function pace() {
  await new Promise((resolve) => setTimeout(resolve, 1100));
}

const w1 = await safe_words('safe_words_1.txt');
const w2 = await safe_words('safe_words_2.txt');

async function make_user(tag) {
  const username = `${tag}_${Date.now().toString(36)}_${Math.floor(Math.random() * 1e6)}`;
  const password = 'chat_pass_123';
  const acct = await post('createAccount', {
    username, password, adult: true, word1: w1[0], word2: w2[0]
  });
  if (!acct.session?.access_token) fail(`createAccount(${tag}): ${JSON.stringify(acct)}`);
  await create_character_for_account({
    base,
    token: acct.session?.access_token,
    word1: w1[0],
    word2: w2[0],
    sex: 'male'
  });
  const login = await post('login', { auth: { username, password } });
  const token = login.session?.access_token;
  const character_id = login.data?.characters?.[0]?.id;
  if (!token || !character_id) fail(`login(${tag}): ${JSON.stringify(login)}`);
  return { username, password, token, character_id, auth: { username, token } };
}

/**
 * Moves a scratch character onto another account. There is no public
 * multi-character creation endpoint yet, so the account-dedupe smoke test uses
 * the disposable test database directly.
 *
 * @param {string} target_username Account that should own the character.
 * @param {number} character_id Character to move.
 */
function move_character_to_account(target_username, character_id) {
  const db_url = process.env.RAVENEST_GAME_DB_URL;
  if (!db_url) {
    fail('RAVENEST_GAME_DB_URL is required for the account-dedupe test');
  }
  const sql =
    `WITH target AS (SELECT id FROM users WHERE username = '${target_username}') ` +
    `UPDATE characters SET user_id = (SELECT id FROM target) ` +
    `WHERE id = ${character_id} RETURNING user_id;`;
  try {
    execFileSync(
      'psql',
      [db_url, '-v', 'ON_ERROR_STOP=1', '-Atc', sql],
      { encoding: 'utf8' }
    );
  } catch (error) {
    fail(`move_character_to_account(${target_username}): ${error}`);
  }
}

/**
 * Creates a scratch account, moves its character onto `account`, then logs the
 * target account back in and returns the attached character.
 *
 * @param {{username: string, password: string, token: string, auth: object}} account
 * @param {string} tag Test label.
 * @returns {Promise<{character_id: number, auth: object}>}
 */
async function attach_secondary_character(account, tag) {
  const secondary = await make_user(tag);
  move_character_to_account(account.username, secondary.character_id);
  const login = await post('login', {
    auth: { username: account.username, password: account.password }
  });
  const token = login.session?.access_token;
  if (token) {
    account.token = token;
    account.auth = { username: account.username, token };
  }
  const characters = login.data?.characters ?? [];
  if (!characters.some((character) => character.id === secondary.character_id)) {
    fail(`attached character missing from login: ${JSON.stringify(login)}`);
  }
  return { character_id: secondary.character_id, auth: account.auth };
}

const a = await make_user('alice');
const b = await make_user('bob');
const device_b = 'smoke-device-b-primary';
const device_b_second = 'smoke-device-b-secondary';
const device_a = 'smoke-device-a-primary';
const device_c = 'smoke-device-c-primary';
log(`accounts: alice=${a.character_id} bob=${b.character_id}`);

// ── 0. Push preference defaults + partial update ────────────────────────────
const prefs_default = data(await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b
}));
expect(
  prefs_default.push_enabled === true &&
    prefs_default.dm_from_friends === true &&
    prefs_default.group_mentions === false &&
    prefs_default.include_body === true,
  `default push preferences: ${JSON.stringify(prefs_default)}`
);

const default_notification_types = Object.fromEntries(
  prefs_default.notification_types.map((entry) => [entry.kind, entry.enabled])
);
expect(
  default_notification_types.group_invite === false &&
    default_notification_types.friend_request === false &&
    default_notification_types.support_reply === true &&
    prefs_default.notification_types.every((entry) => entry.label_text_id),
  `notification-type defaults: ${JSON.stringify(prefs_default.notification_types)}`
);

const prefs_types_on = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  notification_types: { group_invite: true }
}));
const enabled_types_on = Object.fromEntries(
  prefs_types_on.notification_types.map((entry) => [entry.kind, entry.enabled])
);
expect(
  enabled_types_on.group_invite === true &&
    enabled_types_on.friend_request === false,
  `notification-type partial update: ${JSON.stringify(prefs_types_on.notification_types)}`
);

const prefs_bad_notification_type = await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  notification_types: { not_a_kind: true }
});
expect(
  prefs_bad_notification_type.error === 'unknown_notification_type',
  `unknown notification type: ${JSON.stringify(prefs_bad_notification_type)}`
);

const prefs_group = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  group_mentions: true
}));
expect(
  prefs_group.group_mentions === true &&
    prefs_group.push_enabled === true &&
    prefs_group.dm_from_friends === true &&
    prefs_group.include_body === true,
  `partial group_mentions update reset fields: ${JSON.stringify(prefs_group)}`
);

const prefs_body_off = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  include_body: false
}));
expect(
  prefs_body_off.include_body === false &&
    prefs_body_off.push_enabled === true &&
    prefs_body_off.group_mentions === true,
  `include_body update reset fields: ${JSON.stringify(prefs_body_off)}`
);

const prefs_push_off = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  push_enabled: false
}));
expect(
  prefs_push_off.push_enabled === false &&
    prefs_push_off.group_mentions === true &&
    prefs_push_off.dm_from_friends === true,
  `partial push_enabled update reset fields: ${JSON.stringify(prefs_push_off)}`
);

const prefs_empty = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b
}));
expect(
  prefs_empty.push_enabled === false &&
    prefs_empty.group_mentions === true &&
    prefs_empty.include_body === false,
  `empty preference patch changed state: ${JSON.stringify(prefs_empty)}`
);

const prefs_unknown = await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  bogus: true
});
expect(prefs_unknown.error === 'unknown_field', `unknown field: ${JSON.stringify(prefs_unknown)}`);

const prefs_bad_type = await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  push_enabled: 1
});
expect(
  prefs_bad_type.error === 'invalid_push_preference',
  `non-boolean preference: ${JSON.stringify(prefs_bad_type)}`
);

const prefs_restored = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  push_enabled: true,
  dm_from_friends: true,
  group_mentions: false,
  include_body: true,
  notification_types: { group_invite: false }
}));
const restored_notification_types = Object.fromEntries(
  prefs_restored.notification_types.map((entry) => [entry.kind, entry.enabled])
);
expect(
  prefs_restored.push_enabled === true &&
    prefs_restored.dm_from_friends === true &&
    prefs_restored.group_mentions === false &&
    prefs_restored.include_body === true &&
    restored_notification_types.group_invite === false,
  `restore push preferences: ${JSON.stringify(prefs_restored)}`
);
log('push preferences: defaults, partial update, validation');

const prefs_missing_device = await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id
});
expect(
  prefs_missing_device.error === 'device_id_required',
  `missing device_id error: ${JSON.stringify(prefs_missing_device)}`
);
const prefs_invalid_device = await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: 'bad id!'
});
expect(
  prefs_invalid_device.error === 'invalid_device_id',
  `invalid device_id error: ${JSON.stringify(prefs_invalid_device)}`
);
const missing_device_keys = make_push_subscription();
const subscribe_missing_device = await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: `http://127.0.0.1:${push_port}/push?missing_device=1`,
  p256dh: missing_device_keys.p256dh,
  auth: missing_device_keys.auth
});
expect(
  subscribe_missing_device.error === 'device_id_required',
  `subscribePush missing device_id: ${JSON.stringify(subscribe_missing_device)}`
);

// Per-device preference isolation: changing device_b_second must not affect
// device_b's stored defaults.
const prefs_second_default = data(await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second
}));
expect(
  prefs_second_default.push_enabled === true &&
    prefs_second_default.include_body === true &&
    prefs_second_default.group_mentions === false,
  `second device defaults: ${JSON.stringify(prefs_second_default)}`
);
const prefs_second_changed = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  push_enabled: false,
  include_body: false,
  group_mentions: true,
  notification_types: { friend_request: true }
}));
const second_types = Object.fromEntries(
  prefs_second_changed.notification_types.map((entry) => [entry.kind, entry.enabled])
);
expect(
  prefs_second_changed.push_enabled === false &&
    prefs_second_changed.include_body === false &&
    prefs_second_changed.group_mentions === true &&
    second_types.friend_request === true &&
    second_types.group_invite === false,
  `second device prefs: ${JSON.stringify(prefs_second_changed)}`
);
const prefs_primary_after_second = data(await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b
}));
expect(
  prefs_primary_after_second.push_enabled === true &&
    prefs_primary_after_second.include_body === true &&
    prefs_primary_after_second.group_mentions === false &&
    prefs_primary_after_second.notification_types.find(
      (entry) => entry.kind === 'friend_request'
    ).enabled === false,
  `device isolation failed: ${JSON.stringify(prefs_primary_after_second)}`
);
// Restore the second device to defaults so later delivery cases are clear.
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  push_enabled: true,
  dm_from_friends: true,
  group_mentions: false,
  include_body: true,
  notification_types: { friend_request: false }
});
log('push preferences are device-scoped and device_id validated');


// ── 1. Direct chat: open → send → poll → getMessages ────────────────────────
const openedRaw = await post('openDirectChat', { auth: a.auth, character_id: a.character_id, target_character_id: b.character_id });
const opened = data(openedRaw);
const dm = opened.chat_id;
expect(dm, `openDirectChat: ${JSON.stringify(openedRaw)}`);
log(`openDirectChat chat=${dm}`);

await pace();
const sent = data(await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: dm, body: 'hello bob' }));
expect(sent.id && sent.seq === 1, `sendChatMessage: ${JSON.stringify(sent)}`);
log(`sendChatMessage seq=${sent.seq}`);

const bPoll = data(await post('pollChats', { auth: b.auth, character_id: b.character_id, cursor: 0 }));
const gotMsg = (bPoll.messages || []).find((m) => m.id === sent.id);
expect(gotMsg && gotMsg.body === 'hello bob', `poll did not deliver message: ${JSON.stringify(bPoll.messages)}`);
const bMembership = (bPoll.memberships || []).find((m) => m.chat_id === dm);
expect(bMembership && bMembership.unread_count >= 1, `unread not incremented: ${JSON.stringify(bMembership)}`);
expect(
  bMembership.notify_level === 'mentions',
  `new membership notify default: ${JSON.stringify(bMembership.notify_level)}`
);
log(`poll delivered message; unread=${bMembership.unread_count}`);

const history = data(await post('getChatMessages', { auth: b.auth, character_id: b.character_id, chat_id: dm, limit: 50 }));
expect(history.messages?.some((m) => m.id === sent.id), 'getChatMessages missing message');
log(`getChatMessages count=${history.messages.length}`);

// ── 2. markRead ─────────────────────────────────────────────────────────────
await post('markChatRead', { auth: b.auth, character_id: b.character_id, chat_id: dm, seq: sent.seq });
const bPoll2 = data(await post('pollChats', { auth: b.auth, character_id: b.character_id, cursor: bPoll.cursor }));
const bMem2 = (bPoll2.memberships || []).find((m) => m.chat_id === dm);
expect(bMem2 && bMem2.unread_count === 0, `markRead did not clear unread: ${JSON.stringify(bMem2)}`);
log('markRead cleared unread');

// ── 3. edit + delete (tombstone) ────────────────────────────────────────────
const edited = data(await post('editChatMessage', { auth: a.auth, character_id: a.character_id, message_id: sent.id, body: 'hello bob (edited)' }));
expect(edited.version === 2, `edit version: ${JSON.stringify(edited)}`);
const afterEdit = data(await post('getChatMessages', { auth: b.auth, character_id: b.character_id, chat_id: dm, limit: 50 }));
expect(afterEdit.messages.find((m) => m.id === sent.id)?.body === 'hello bob (edited)', 'edit not reflected');
log('edit reflected (version 2)');

await pace();
const secondRaw = await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: dm, body: 'delete me' });
const second = data(secondRaw);
expect(second.id, `second send: ${JSON.stringify(secondRaw)}`);
const delRaw = await post('deleteChatMessage', { auth: a.auth, character_id: a.character_id, message_id: second.id });
const del = data(delRaw);
expect(del.change_id, `delete: ${JSON.stringify(delRaw)}`);
const afterDel = data(await post('getChatMessages', { auth: b.auth, character_id: b.character_id, chat_id: dm, limit: 50 }));
const tomb = afterDel.messages.find((m) => m.id === second.id);
expect(tomb && tomb.deleted === true, `tombstone missing: ${JSON.stringify(tomb)}`);
log('delete produced a tombstone');

// ── 3b. Web Push mute gate ──────────────────────────────────────────────────
const push_config = data(await post('getPushConfig', { auth: b.auth, character_id: b.character_id }));
expect(push_config.enabled === true && push_config.public_key, `push config not enabled: ${JSON.stringify(push_config)}`);
expect(push_config.key_id === 'smoke', `unexpected push key id: ${JSON.stringify(push_config.key_id)}`);

// The DM starts at mentions (non-friends do not push by default). Opt this
// chat into all messages so the delivery/mute probes have an eligible target.
await post('setChatSettings', {
  auth: b.auth,
  character_id: b.character_id,
  chat_id: dm,
  notify_level: 'all'
});

const push_subscription = make_push_subscription();

// Production-style unsafe endpoints are rejected before storage. The valid
// loopback HTTP endpoint below is accepted only because the smoke content root
// enables allow_insecure_test_endpoints.
const invalid_endpoints = [
  'http://example.com/push',
  'https://127.0.0.1/push',
  'https://user:pass@fcm.googleapis.com/push',
  'https://fcm.googleapis.com:8443/push',
  'https://fcm.googleapis.com/push#fragment'
];
for (const endpoint of invalid_endpoints) {
  const rejected = await post('subscribePush', {
    auth: b.auth,
    character_id: b.character_id,
    device_id: device_b,
    endpoint,
    p256dh: push_subscription.p256dh,
    auth: push_subscription.auth
  });
  expect(
    rejected.error === 'invalid_subscription',
    `unsafe endpoint accepted (${endpoint}): ${JSON.stringify(rejected)}`
  );
}
log('unsafe push endpoints rejected');

const subscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: `http://127.0.0.1:${push_port}/push`,
  p256dh: push_subscription.p256dh,
  auth: push_subscription.auth,
  send_test: true
}));
expect(subscribed.subscribed === true, `subscribePush: ${JSON.stringify(subscribed)}`);
expect(subscribed.test_queued === true, `test ping was not queued: ${JSON.stringify(subscribed)}`);
log('subscribePush registered mock endpoint');

// The test ping is asynchronous. Wait for it before clearing the mock log so it
// cannot race the push-enabled/mute assertions below.
const test_ping_count = await wait_for_push_count_for('/push', 1, 3000);
expect(test_ping_count === 1, `expected one test ping, got ${test_ping_count}`);
const test_ping = push_requests[0];
expect(
  String(test_ping.headers.authorization || '').startsWith('vapid t='),
  `test ping authorization header: ${JSON.stringify(test_ping.headers.authorization)}`
);
expect(
  test_ping.headers['content-encoding'] === 'aes128gcm',
  `test ping content encoding: ${JSON.stringify(test_ping.headers['content-encoding'])}`
);
expect(test_ping.body.length > 0, 'test ping body was empty');
push_requests.length = 0;
log('test notification delivered');

// Silent lifecycle sync must not send a test notification.
const no_test_endpoint = `http://127.0.0.1:${push_port}/push?no_test=1`;
const no_test_subscription = make_push_subscription();
const noTestSubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: no_test_endpoint,
  p256dh: no_test_subscription.p256dh,
  auth: no_test_subscription.auth,
  send_test: false
}));
expect(
  noTestSubscribed.test_queued === false,
  `send_test:false queued a test ping: ${JSON.stringify(noTestSubscribed)}`
);
const no_test_push_count = await wait_for_push_count_for('/push?no_test=1', 0, 500);
expect(no_test_push_count === 0, `send_test:false produced ${no_test_push_count} push(es)`);
await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: no_test_endpoint
});
push_requests.length = 0;
log('send_test:false skipped the test ping');

await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  push_enabled: false
});
push_requests.length = 0;
await pace();
const disabledSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'disabled push probe'
}));
expect(disabledSend.id, `disabled probe send: ${JSON.stringify(disabledSend)}`);
const disabled_push_count = await wait_for_push_count_for('/push', 0, 300);
expect(disabled_push_count === 0, `push_enabled=false produced ${disabled_push_count} push(es)`);
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  push_enabled: true
});
log('push_enabled=false suppressed push');

await post('setChatSettings', {
  auth: b.auth,
  character_id: b.character_id,
  chat_id: dm,
  muted: true
});
push_requests.length = 0;
await pace();
const mutedSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'muted push probe'
}));
expect(mutedSend.id, `muted probe send: ${JSON.stringify(mutedSend)}`);
const muted_push_count = await wait_for_push_count_for('/push', 0, 300);
expect(muted_push_count === 0, `muted chat produced ${muted_push_count} push(es)`);
log('muted chat suppressed push');

await post('setChatSettings', {
  auth: b.auth,
  character_id: b.character_id,
  chat_id: dm,
  muted: false
});
push_requests.length = 0;
await pace();
const unmutedSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'unmuted push probe'
}));
expect(unmutedSend.id, `unmuted probe send: ${JSON.stringify(unmutedSend)}`);
const unmuted_push_count = await wait_for_push_count_for('/push', 1, 2000);
expect(unmuted_push_count === 1, `unmuted chat produced ${unmuted_push_count} push(es)`);
const delivered_push = push_requests[0];
expect(
  String(delivered_push.headers.authorization || '').startsWith('vapid t='),
  `push authorization header: ${JSON.stringify(delivered_push.headers.authorization)}`
);
expect(
  delivered_push.headers['content-encoding'] === 'aes128gcm',
  `push content encoding: ${JSON.stringify(delivered_push.headers['content-encoding'])}`
);
expect(delivered_push.body.length > 0, 'push body was empty');
log('unmuted chat delivered one VAPID push');

// Per-device delivery: a second device on the same account has independent
// preferences. Disabling push on device two suppresses only that device.
const second_device_endpoint = `http://127.0.0.1:${push_port}/push?device_second=1`;
const second_device_subscription = make_push_subscription();
const secondDeviceSubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  endpoint: second_device_endpoint,
  p256dh: second_device_subscription.p256dh,
  auth: second_device_subscription.auth,
  send_test: false
}));
expect(
  secondDeviceSubscribed.subscribed === true,
  `second device subscribe: ${JSON.stringify(secondDeviceSubscribed)}`
);
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  push_enabled: false
});
push_requests.length = 0;
await pace();
const deviceScopedSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'device scoped push probe'
}));
expect(deviceScopedSend.id, `device-scoped probe send: ${JSON.stringify(deviceScopedSend)}`);
const primaryDeviceCount = await wait_for_push_count_for('/push', 1, 2000);
const secondDeviceCount = await wait_for_push_count_for('/push?device_second=1', 0, 300);
expect(primaryDeviceCount === 1, `primary device got ${primaryDeviceCount} pushes`);
expect(secondDeviceCount === 0, `disabled second device got ${secondDeviceCount} pushes`);

// Re-enable device two with preview off; both devices receive independently.
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  push_enabled: true,
  include_body: false
});
push_requests.length = 0;
await pace();
const bothDevicesSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'two device push probe'
}));
expect(bothDevicesSend.id, `both-devices probe send: ${JSON.stringify(bothDevicesSend)}`);
const bothPrimaryCount = await wait_for_push_count_for('/push', 1, 2000);
const bothSecondCount = await wait_for_push_count_for('/push?device_second=1', 1, 2000);
expect(bothPrimaryCount === 1, `primary device got ${bothPrimaryCount} pushes`);
expect(bothSecondCount === 1, `second device got ${bothSecondCount} pushes`);
await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: second_device_endpoint
});
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b_second,
  push_enabled: true,
  include_body: true
});
push_requests.length = 0;
log('per-device push eligibility/preview routing ok');

// The send path must not wait for a slow push service. The delayed endpoint is
// a second account subscription, so the message produces one immediate and one
// delayed request.
push_requests.length = 0;
const delayed_endpoint = `http://127.0.0.1:${push_port}/push?delay_ms=1000`;
const delayed_subscription = make_push_subscription();
const delayedSubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: delayed_endpoint,
  p256dh: delayed_subscription.p256dh,
  auth: delayed_subscription.auth,
  send_test: true
}));
expect(delayedSubscribed.test_queued === true, `delayed test ping not queued: ${JSON.stringify(delayedSubscribed)}`);
const delayed_test_count = await wait_for_push_count_for('/push?delay_ms=1000', 1, 4000);
expect(delayed_test_count === 1, `expected one delayed test ping, got ${delayed_test_count}`);
push_requests.length = 0;
await pace();
const latency_start = Date.now();
const latencySend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'async delivery latency probe'
}));
const latency_ms = Date.now() - latency_start;
expect(latencySend.id, `latency probe send: ${JSON.stringify(latencySend)}`);
expect(latency_ms < 1000, `sendChatMessage waited ${latency_ms}ms on a slow push endpoint`);
const latency_primary_count = await wait_for_push_count_for('/push', 1, 5000);
const latency_delayed_count = await wait_for_push_count_for(
  '/push?delay_ms=1000',
  1,
  5000
);
expect(
  latency_primary_count >= 1 && latency_delayed_count >= 1,
  `slow endpoint deliveries missing: primary=${latency_primary_count} delayed=${latency_delayed_count}`
);
push_requests.length = 0;
log(`chat send returned in ${latency_ms}ms while push delivery continued asynchronously`);

const mock_endpoint = `http://127.0.0.1:${push_port}/push`;
const unsubscribed_once = data(await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: mock_endpoint
}));
expect(unsubscribed_once.subscribed === false, `unsubscribePush: ${JSON.stringify(unsubscribed_once)}`);
const unsubscribed_twice = await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: mock_endpoint
});
expect(!unsubscribed_twice.error, `second unsubscribePush: ${JSON.stringify(unsubscribed_twice)}`);
await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: delayed_endpoint
});

push_requests.length = 0;
await pace();
const afterUnsubscribeSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'after unsubscribe probe'
}));
expect(afterUnsubscribeSend.id, `after-unsubscribe send: ${JSON.stringify(afterUnsubscribeSend)}`);
const after_unsubscribe_count = await wait_for_push_count_for('/push', 0, 300);
expect(
  after_unsubscribe_count === 0,
  `unsubscribed endpoint produced ${after_unsubscribe_count} push(es)`
);
log('unsubscribePush is idempotent and stops delivery');

// Retryable failures are retried with backoff. The first request is the test
// ping; the next two are the initial delivery and its retry.
const retry_endpoint = `http://127.0.0.1:${push_port}/push?status_after=1&status=500`;
const retry_subscription = make_push_subscription();
const retrySubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: retry_endpoint,
  p256dh: retry_subscription.p256dh,
  auth: retry_subscription.auth,
  send_test: true
}));
expect(retrySubscribed.test_queued === true, `retry test ping not queued: ${JSON.stringify(retrySubscribed)}`);
const retry_test_count = await wait_for_push_count_for(
  '/push?status_after=1&status=500',
  1,
  3000
);
expect(retry_test_count >= 1, `retry test ping missing: ${retry_test_count}`);
push_requests.length = 0;
await pace();
const retrySend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'retry probe'
}));
expect(retrySend.id, `retry probe send: ${JSON.stringify(retrySend)}`);
const retry_count = await wait_for_push_count_for(
  '/push?status_after=1&status=500',
  2,
  5000
);
expect(retry_count >= 2, `retryable failure was not retried: ${retry_count}`);
await post('unsubscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: retry_endpoint
});
push_requests.length = 0;
log('retryable push failure retried');

// A 410 prunes the subscription; the next message produces no request.
const gone_endpoint = `http://127.0.0.1:${push_port}/push?gone_after=1`;
const gone_subscription = make_push_subscription();
const goneSubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: gone_endpoint,
  p256dh: gone_subscription.p256dh,
  auth: gone_subscription.auth,
  send_test: true
}));
expect(goneSubscribed.test_queued === true, `gone test ping not queued: ${JSON.stringify(goneSubscribed)}`);
const gone_test_count = await wait_for_push_count_for(
  '/push?gone_after=1',
  1,
  3000
);
expect(gone_test_count >= 1, `gone test ping missing: ${gone_test_count}`);
push_requests.length = 0;
await pace();
const goneSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'gone probe'
}));
expect(goneSend.id, `gone probe send: ${JSON.stringify(goneSend)}`);
const gone_delivery_count = await wait_for_push_count_for(
  '/push?gone_after=1',
  1,
  3000
);
expect(gone_delivery_count >= 1, `410 delivery missing: ${gone_delivery_count}`);
push_requests.length = 0;
await pace();
const postGoneSend = data(await post('sendChatMessage', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dm,
  body: 'post-gone probe'
}));
expect(postGoneSend.id, `post-gone send: ${JSON.stringify(postGoneSend)}`);
const post_gone_count = await wait_for_push_count_for('/push?gone_after=1', 0, 500);
expect(post_gone_count === 0, `pruned subscription produced ${post_gone_count} push(es)`);
log('410 pruned the subscription');

// ── 3b. one logical push per account, not per character ─────────────────────
const c = await make_user('carol');
const a2 = await attach_secondary_character(a, 'alice_alt');
log(`account dedupe: carol=${c.character_id} alice_alt=${a2.character_id}`);

const dedupe_group = data(await post('createGroupChat', {
  auth: a.auth,
  character_id: a.character_id,
  name: 'Dedupe Warband'
}));
const dedupe_chat = dedupe_group.chat_id;
expect(dedupe_chat, `dedupe createGroupChat: ${JSON.stringify(dedupe_group)}`);

for (const target of [
  { auth: a.auth, character_id: a2.character_id },
  { auth: b.auth, character_id: b.character_id },
  { auth: c.auth, character_id: c.character_id }
]) {
  const invited = await post('inviteToGroup', {
    auth: a.auth,
    character_id: a.character_id,
    chat_id: dedupe_chat,
    target_character_id: target.character_id
  });
  expect(!invited.error, `dedupe invite(${target.character_id}): ${JSON.stringify(invited)}`);
  const poll = data(await post('pollChats', {
    auth: target.auth,
    character_id: target.character_id,
    cursor: 0
  }));
  expect(
    poll.invites?.some((invite) => invite.chat_id === dedupe_chat),
    `dedupe invite not polled(${target.character_id}): ${JSON.stringify(poll.invites)}`
  );
  const accepted = await post('acceptGroupInvite', {
    auth: target.auth,
    character_id: target.character_id,
    chat_id: dedupe_chat
  });
  expect(!accepted.error, `dedupe accept(${target.character_id}): ${JSON.stringify(accepted)}`);
}

for (const character_id of [a.character_id, a2.character_id, c.character_id]) {
  const auth = character_id === c.character_id ? c.auth : a.auth;
  const settings = await post('setChatSettings', {
    auth,
    character_id,
    chat_id: dedupe_chat,
    notify_level: 'all',
    muted: false
  });
  expect(!settings.error, `dedupe settings(${character_id}): ${JSON.stringify(settings)}`);
}

const dedupe_a_path = '/push?account_dedupe=1';
const dedupe_c_path = '/push?account_dedupe_c=1';
const dedupe_a_endpoint = `http://127.0.0.1:${push_port}${dedupe_a_path}`;
const dedupe_c_endpoint = `http://127.0.0.1:${push_port}${dedupe_c_path}`;
const dedupe_a_subscription = make_push_subscription();
const dedupe_c_subscription = make_push_subscription();
const dedupe_a_sub = data(await post('subscribePush', {
  auth: a.auth,
  character_id: a.character_id,
  device_id: device_a,
  endpoint: dedupe_a_endpoint,
  p256dh: dedupe_a_subscription.p256dh,
  auth: dedupe_a_subscription.auth,
  send_test: false
}));
const dedupe_c_sub = data(await post('subscribePush', {
  auth: c.auth,
  character_id: c.character_id,
  device_id: device_c,
  endpoint: dedupe_c_endpoint,
  p256dh: dedupe_c_subscription.p256dh,
  auth: dedupe_c_subscription.auth,
  send_test: false
}));
expect(dedupe_a_sub.subscribed === true, `dedupe A subscribe: ${JSON.stringify(dedupe_a_sub)}`);
expect(dedupe_c_sub.subscribed === true, `dedupe C subscribe: ${JSON.stringify(dedupe_c_sub)}`);

async function send_dedupe_probe(body) {
  push_requests.length = 0;
  await pace();
  const sent_probe = data(await post('sendChatMessage', {
    auth: b.auth,
    character_id: b.character_id,
    chat_id: dedupe_chat,
    body
  }));
  expect(sent_probe.id, `dedupe send: ${JSON.stringify(sent_probe)}`);
}

// Two characters on A in one chat produce one A push, plus one for C.
await send_dedupe_probe('same account hello');
const dedupe_a_once = await wait_for_push_count_for(dedupe_a_path, 1, 3000);
const dedupe_c_once = await wait_for_push_count_for(dedupe_c_path, 1, 3000);
expect(dedupe_a_once === 1, `account dedupe A produced ${dedupe_a_once} pushes`);
expect(dedupe_c_once === 1, `account dedupe C produced ${dedupe_c_once} pushes`);

// One muted + one unmuted character on A still produces one account push.
await post('setChatSettings', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dedupe_chat,
  muted: true
});
await send_dedupe_probe('one unmuted character');
const dedupe_a_unmuted = await wait_for_push_count_for(dedupe_a_path, 1, 3000);
expect(dedupe_a_unmuted === 1, `muted+unmuted produced ${dedupe_a_unmuted} pushes`);

// Both characters muted: no A push.
await post('setChatSettings', {
  auth: a.auth,
  character_id: a2.character_id,
  chat_id: dedupe_chat,
  muted: true
});
await send_dedupe_probe('both characters muted');
const dedupe_a_muted = await wait_for_push_count_for(dedupe_a_path, 0, 500);
expect(dedupe_a_muted === 0, `both muted produced ${dedupe_a_muted} pushes`);

// Mentions are deduped generally; one mention on a two-character account is
// still one account push.
for (const character_id of [a.character_id, a2.character_id]) {
  await post('setChatSettings', {
    auth: a.auth,
    character_id,
    chat_id: dedupe_chat,
    notify_level: 'mentions',
    muted: false
  });
  await post('setPushPreferences', {
    auth: a.auth,
    character_id,
    device_id: device_a,
    group_mentions: true
  });
}
const a1_profile = data(await post('getCharacter', {
  auth: a.auth,
  character_id: a.character_id
}));
const a1_name = a1_profile.display_name ?? a1_profile.safe_display_name;
expect(a1_name, `dedupe A1 name missing: ${JSON.stringify(a1_profile)}`);
await send_dedupe_probe(`@${a1_name} account dedupe mention`);
const dedupe_a_mention = await wait_for_push_count_for(dedupe_a_path, 1, 3000);
expect(dedupe_a_mention === 1, `mention dedupe produced ${dedupe_a_mention} pushes`);

// Mention does not override the muted character's mute. A2 is mentions-only
// and is not mentioned, so the account has no eligible character.
await post('setChatSettings', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dedupe_chat,
  muted: true
});
await send_dedupe_probe(`@${a1_name} muted mention`);
const dedupe_a_muted_mention = await wait_for_push_count_for(dedupe_a_path, 0, 500);
expect(
  dedupe_a_muted_mention === 0,
  `muted mention produced ${dedupe_a_muted_mention} pushes`
);

await post('setChatSettings', {
  auth: a.auth,
  character_id: a.character_id,
  chat_id: dedupe_chat,
  muted: false
});
await post('unsubscribePush', {
  auth: a.auth,
  character_id: a.character_id,
  endpoint: dedupe_a_endpoint
});
await post('unsubscribePush', {
  auth: c.auth,
  character_id: c.character_id,
  endpoint: dedupe_c_endpoint
});
push_requests.length = 0;
log('account-level push dedupe + per-character mute ok');

// ── 4. reaction + bookmark ──────────────────────────────────────────────────
const react = data(await post('addChatReaction', { auth: b.auth, character_id: b.character_id, message_id: sent.id, reaction_id: 'thumbs_up' }));
expect(react.reactions?.some((r) => r.emoji === '👍' && r.character_ids.includes(b.character_id)), `reaction: ${JSON.stringify(react)}`);
await post('removeChatReaction', { auth: b.auth, character_id: b.character_id, message_id: sent.id, reaction_id: 'thumbs_up' });
log('reaction add/remove ok');

await post('addChatBookmark', { auth: b.auth, character_id: b.character_id, message_id: sent.id });
const bookmarks = data(await post('getChatBookmarks', { auth: b.auth, character_id: b.character_id }));
expect(bookmarks.messages?.some((m) => m.id === sent.id), `bookmark: ${JSON.stringify(bookmarks)}`);
log('bookmark ok');

// ── 5. friends: request → accept ────────────────────────────────────────────
// The earlier push lifecycle tests unsubscribe the mock endpoint. Re-subscribe
// so the account-notification delivery path has a live device again.
const account_push_subscription = make_push_subscription();
const account_push_subscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  endpoint: mock_endpoint,
  p256dh: account_push_subscription.p256dh,
  auth: account_push_subscription.auth,
  send_test: false
}));
expect(
  account_push_subscribed.subscribed === true,
  `account push re-subscribe: ${JSON.stringify(account_push_subscribed)}`
);
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  notification_types: { friend_request: true }
});
push_requests.length = 0;
const fr = await post('sendFriendRequest', { auth: a.auth, character_id: a.character_id, target_character_id: b.character_id });
expect(!fr.error, `sendFriendRequest: ${JSON.stringify(fr)}`);
const friend_push_count = await wait_for_push_count_for('/push', 1, 2000);
expect(friend_push_count === 1, `friend request produced ${friend_push_count} push(es)`);
const bNotificationsAfterFriend = data(await post('getNotifications', {
  auth: b.auth
}));
expect(
  bNotificationsAfterFriend.notifications?.some(
    (notification) => notification.kind === 'friend_request'
  ),
  `friend request notification missing: ${JSON.stringify(bNotificationsAfterFriend)}`
);
const bFriends = data(await post('getFriends', { auth: b.auth, character_id: b.character_id }));
expect(bFriends.incoming_requests?.some((r) => r.character_id === a.character_id), 'incoming request missing');
const acc = data(await post('acceptFriendRequest', { auth: b.auth, character_id: b.character_id, target_character_id: a.character_id }));
expect(acc.friend_character_id === a.character_id, `accept: ${JSON.stringify(acc)}`);
const aFriends = data(await post('getFriends', { auth: a.auth, character_id: a.character_id }));
expect(aFriends.friends?.some((f) => f.character_id === b.character_id), 'friendship not stored');
log('friend request accepted; DM eagerly created');

// ── 6. groups: create → invite → accept → send → leave ──────────────────────
const group = data(await post('createGroupChat', { auth: a.auth, character_id: a.character_id, name: 'Test Warband' }));
const group_id = group.chat_id;
expect(group_id, `createGroupChat: ${JSON.stringify(group)}`);
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  device_id: device_b,
  notification_types: { group_invite: true }
});
push_requests.length = 0;
await post('inviteToGroup', { auth: a.auth, character_id: a.character_id, chat_id: group_id, target_character_id: b.character_id });
const group_push_count = await wait_for_push_count_for('/push', 1, 2000);
expect(group_push_count === 1, `group invite produced ${group_push_count} push(es)`);
const bNotificationsAfterInvite = data(await post('getNotifications', {
  auth: b.auth
}));
expect(
  bNotificationsAfterInvite.notifications?.some(
    (notification) => notification.kind === 'group_invite'
  ),
  `group invite notification missing: ${JSON.stringify(bNotificationsAfterInvite)}`
);
const bInvitePoll = data(await post('pollChats', { auth: b.auth, character_id: b.character_id, cursor: 0 }));
expect(bInvitePoll.invites?.some((i) => i.chat_id === group_id), `group invite not polled: ${JSON.stringify(bInvitePoll.invites)}`);
await post('acceptGroupInvite', { auth: b.auth, character_id: b.character_id, chat_id: group_id });
await pace();
const groupMsg = data(await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: group_id, body: 'rally here' }));
expect(groupMsg.id, `group send: ${JSON.stringify(groupMsg)}`);
const bGroupPoll = data(await post('pollChats', { auth: b.auth, character_id: b.character_id, cursor: bInvitePoll.cursor }));
expect((bGroupPoll.messages || []).some((m) => m.id === groupMsg.id), 'group message not delivered');
log('group create/invite/accept/send ok');

const kick = await post('kickMember', { auth: a.auth, character_id: a.character_id, chat_id: group_id, target_character_id: b.character_id });
expect(!kick.error, `kick: ${JSON.stringify(kick)}`);
const banned = await post('banFromChat', { auth: a.auth, character_id: a.character_id, chat_id: group_id, target_character_id: b.character_id, reason: 'test' });
expect(!banned.error, `ban: ${JSON.stringify(banned)}`);
log('kick + ban ok');

// ── 7. block: DM send must fail ─────────────────────────────────────────────
await post('blockUser', { auth: b.auth, character_id: b.character_id, target_character_id: a.character_id });
const blockedSend = await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: dm, body: 'are you there?' });
expect(blockedSend.error === 'blocked', `expected blocked send, got ${JSON.stringify(blockedSend)}`);
await post('unblockUser', { auth: b.auth, character_id: b.character_id, target_character_id: a.character_id });
log('block prevents DM; unblock ok');

// ── 8. wildlands: send + poll ───────────────────────────────────────────────
const aChats = data(await post('getChats', { auth: a.auth, character_id: a.character_id }));
const wild = aChats.wildlands_chat_id;
expect(wild, `wildlands_chat_id missing: ${JSON.stringify(aChats)}`);
await pace();
const wildMsg = data(await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: wild, body: 'greetings, travellers' }));
expect(wildMsg.id, `wildlands send: ${JSON.stringify(wildMsg)}`);
const wildPoll = data(await post('pollWildlands', { auth: a.auth, character_id: a.character_id, cursor: 0 }));
expect((wildPoll.messages || []).some((m) => m.id === wildMsg.id), 'wildlands poll missing message');
log('wildlands send/poll ok');

// ── 9. rate limit + length limit ────────────────────────────────────────────
const tooLong = await post('sendChatMessage', { auth: a.auth, character_id: a.character_id, chat_id: dm, body: 'x'.repeat(5000) });
expect(tooLong.error === 'message_too_long', `expected message_too_long, got ${JSON.stringify(tooLong)}`);
log('length limit enforced');

await close_push_server();
console.log(out.join('\n'));
console.log('Chat smoke PASSED');
process.exit(0);
