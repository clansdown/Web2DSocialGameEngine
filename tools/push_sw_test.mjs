#!/usr/bin/env node
// Regression test for the service-worker notification formatting helpers.
// Run: node tools/push_sw_test.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(
  new URL('../client/public/push_sw_logic.js', import.meta.url),
  'utf8'
);
const context = vm.createContext({});
vm.runInContext(source, context, { filename: 'push_sw_logic.js' });
const push = context.RavenestPush;
assert.ok(push, 'RavenestPush was not installed');

const base = {
  title: 'Alys',
  body: 'hello',
  summary: '{count} new messages',
  more_suffix: '(+{count})',
  chat_id: 'c_one',
  message_id: 'm_one',
  message_seq: 7,
  timestamp: 123456,
  preview_enabled: true,
  url: '/#/activity/chat/c_one/message/m_one?seq=7'
};

const first = push.build_notification(base, []);
assert.equal(first.title, 'Alys');
assert.equal(first.options.body, 'hello');
assert.equal(first.options.tag, 'c_one');
assert.equal(first.options.renotify, false);
assert.equal(first.options.data.count, 1);
assert.equal(first.options.data.message_id, 'm_one');
assert.equal(first.options.data.message_seq, 7);
assert.equal(first.options.icon, undefined);

const second = push.build_notification(base, [
  { data: { count: 1 } }
]);
assert.equal(second.options.body, 'hello (+1)');
assert.equal(second.options.renotify, true);
assert.equal(second.options.data.count, 2);

const hidden = push.build_notification(
  { ...base, preview_enabled: false },
  [{ data: { count: 2 } }]
);
assert.equal(hidden.options.body, '3 new messages');
assert.equal(hidden.options.data.count, 3);

const empty = push.build_notification({}, []);
assert.equal(empty.title, '');
assert.equal(empty.options.body, '');
assert.equal(empty.options.data.count, 1);
assert.equal(empty.options.data.url, '/#/');

const account = push.build_notification(
  {
    title: 'Support',
    body: 'Staff has replied.',
    notification_id: 'ntf_one',
    notification_kind: 'support_reply',
    tag: 'ntf_one',
    url: '/#/activity/support/t_1',
    timestamp: 123456
  },
  [{ data: { count: 9 } }]
);
assert.equal(account.title, 'Support');
assert.equal(account.options.body, 'Staff has replied.');
assert.equal(account.options.tag, 'ntf_one');
assert.equal(account.options.renotify, false);
assert.equal(account.options.data.count, 1);
assert.equal(account.options.data.notification_id, 'ntf_one');
assert.equal(account.options.data.notification_kind, 'support_reply');
assert.equal(account.options.data.tag, 'ntf_one');
assert.equal(account.options.data.url, '/#/activity/support/t_1');

const count = push.existing_notification_count([
  { data: { count: 2 } },
  { data: { count: 9 } },
  null
]);
assert.equal(count, 9);

console.log('push_sw_test: PASS');
