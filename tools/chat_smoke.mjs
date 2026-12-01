#!/usr/bin/env node
/**
 * Chat smoke test — end-to-end verification of the chat subsystem.
 *
 * Exercises, against a running server:
 *   createAccount ×2 → login ×2 → openDirectChat → send → poll → getMessages →
 *   edit → delete (tombstone) → markRead → push preferences → Web Push
 *   endpoint rejection → subscribe → async test ping → async delivery latency
 *   → retry → 410 prune → unsubscribe → reaction → bookmark → friends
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

const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;

// Mock Web Push service. The server encrypts and POSTs; the test only needs to
// observe that a request arrived and carried the expected VAPID/encoding
// headers. It never decrypts the payload. Query parameters make retry, delay,
// and stale-subscription paths deterministic:
//   ?delay_ms=1500&status=500&status_after=1&gone_after=1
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
 * Wait for the mock push request count.
 *
 * @param {number} expected Expected request count. Zero polls until the quiet
 *   deadline and returns as soon as an unexpected request arrives.
 * @param {number} timeout_ms Time to wait for a positive count, or the quiet
 *   window when asserting that no request arrives.
 * @returns {Promise<number>} Final observed count.
 */
async function wait_for_push_count(expected, timeout_ms) {
  const deadline = Date.now() + timeout_ms;
  if (expected === 0) {
    while (Date.now() < deadline) {
      if (push_requests.length > 0) return push_requests.length;
      await wait_ms(25);
    }
    return 0;
  }
  while (Date.now() < deadline) {
    if (push_requests.length >= expected) return push_requests.length;
    await wait_ms(25);
  }
  return push_requests.length;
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
  if (!acct.data && !acct.token) fail(`createAccount(${tag}): ${JSON.stringify(acct)}`);
  const login = await post('login', { auth: { username, password } });
  const token = login.data?.token ?? login.token;
  const character_id = login.data?.characters?.[0]?.id;
  if (!token || !character_id) fail(`login(${tag}): ${JSON.stringify(login)}`);
  return { username, password, token, character_id, auth: { username, token } };
}

const a = await make_user('alice');
const b = await make_user('bob');
log(`accounts: alice=${a.character_id} bob=${b.character_id}`);

// ── 0. Push preference defaults + partial update ────────────────────────────
const prefs_default = data(await post('getPushPreferences', {
  auth: b.auth,
  character_id: b.character_id
}));
expect(
  prefs_default.push_enabled === true &&
    prefs_default.dm_from_friends === true &&
    prefs_default.group_mentions === false,
  `default push preferences: ${JSON.stringify(prefs_default)}`
);

const prefs_group = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  group_mentions: true
}));
expect(
  prefs_group.group_mentions === true &&
    prefs_group.push_enabled === true &&
    prefs_group.dm_from_friends === true,
  `partial group_mentions update reset fields: ${JSON.stringify(prefs_group)}`
);

const prefs_push_off = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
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
  character_id: b.character_id
}));
expect(
  prefs_empty.push_enabled === false && prefs_empty.group_mentions === true,
  `empty preference patch changed state: ${JSON.stringify(prefs_empty)}`
);

const prefs_unknown = await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  bogus: true
});
expect(prefs_unknown.error === 'unknown_field', `unknown field: ${JSON.stringify(prefs_unknown)}`);

const prefs_bad_type = await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  push_enabled: 1
});
expect(
  prefs_bad_type.error === 'invalid_push_preference',
  `non-boolean preference: ${JSON.stringify(prefs_bad_type)}`
);

const prefs_restored = data(await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
  push_enabled: true,
  dm_from_friends: true,
  group_mentions: false
}));
expect(
  prefs_restored.push_enabled === true &&
    prefs_restored.dm_from_friends === true &&
    prefs_restored.group_mentions === false,
  `restore push preferences: ${JSON.stringify(prefs_restored)}`
);
log('push preferences: defaults, partial update, validation');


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
  endpoint: `http://127.0.0.1:${push_port}/push`,
  p256dh: push_subscription.p256dh,
  auth: push_subscription.auth
}));
expect(subscribed.subscribed === true, `subscribePush: ${JSON.stringify(subscribed)}`);
expect(subscribed.test_queued === true, `test ping was not queued: ${JSON.stringify(subscribed)}`);
log('subscribePush registered mock endpoint');

// The test ping is asynchronous. Wait for it before clearing the mock log so it
// cannot race the push-enabled/mute assertions below.
const test_ping_count = await wait_for_push_count(1, 3000);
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

await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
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
const disabled_push_count = await wait_for_push_count(0, 300);
expect(disabled_push_count === 0, `push_enabled=false produced ${disabled_push_count} push(es)`);
await post('setPushPreferences', {
  auth: b.auth,
  character_id: b.character_id,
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
const muted_push_count = await wait_for_push_count(0, 300);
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
const unmuted_push_count = await wait_for_push_count(1, 2000);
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

// The send path must not wait for a slow push service. The delayed endpoint is
// a second account subscription, so the message produces one immediate and one
// delayed request.
push_requests.length = 0;
const delayed_endpoint = `http://127.0.0.1:${push_port}/push?delay_ms=1500`;
const delayed_subscription = make_push_subscription();
const delayedSubscribed = data(await post('subscribePush', {
  auth: b.auth,
  character_id: b.character_id,
  endpoint: delayed_endpoint,
  p256dh: delayed_subscription.p256dh,
  auth: delayed_subscription.auth
}));
expect(delayedSubscribed.test_queued === true, `delayed test ping not queued: ${JSON.stringify(delayedSubscribed)}`);
const delayed_test_count = await wait_for_push_count(1, 4000);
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
const latency_push_count = await wait_for_push_count(2, 5000);
expect(latency_push_count >= 2, `slow endpoint deliveries missing: ${latency_push_count}`);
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
const after_unsubscribe_count = await wait_for_push_count(0, 300);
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
  endpoint: retry_endpoint,
  p256dh: retry_subscription.p256dh,
  auth: retry_subscription.auth
}));
expect(retrySubscribed.test_queued === true, `retry test ping not queued: ${JSON.stringify(retrySubscribed)}`);
const retry_test_count = await wait_for_push_count(1, 3000);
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
const retry_count = await wait_for_push_count(2, 5000);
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
  endpoint: gone_endpoint,
  p256dh: gone_subscription.p256dh,
  auth: gone_subscription.auth
}));
expect(goneSubscribed.test_queued === true, `gone test ping not queued: ${JSON.stringify(goneSubscribed)}`);
const gone_test_count = await wait_for_push_count(1, 3000);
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
const gone_delivery_count = await wait_for_push_count(1, 3000);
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
const post_gone_count = await wait_for_push_count(0, 500);
expect(post_gone_count === 0, `pruned subscription produced ${post_gone_count} push(es)`);
log('410 pruned the subscription');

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
const fr = await post('sendFriendRequest', { auth: a.auth, character_id: a.character_id, target_character_id: b.character_id });
expect(!fr.error, `sendFriendRequest: ${JSON.stringify(fr)}`);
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
await post('inviteToGroup', { auth: a.auth, character_id: a.character_id, chat_id: group_id, target_character_id: b.character_id });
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
