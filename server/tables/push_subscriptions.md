# push_subscriptions Table

Web Push subscriptions, keyed on **account** (all characters of an account).
Stored in `ravenest_chat`.

## Schema

```sql
CREATE TABLE push_subscriptions (
    id TEXT PRIMARY KEY,
    account_id INTEGER NOT NULL,
    device_id TEXT NOT NULL DEFAULT '',
    endpoint TEXT NOT NULL,
    p256dh TEXT NOT NULL,
    auth TEXT NOT NULL,
    vapid_key_id TEXT,
    created_at INTEGER NOT NULL,
    last_success_at INTEGER,
    fail_count INTEGER NOT NULL DEFAULT 0,
    first_failure_at INTEGER,
    last_failure_at INTEGER,
    last_failure_status INTEGER NOT NULL DEFAULT 0,
    last_failure_reason TEXT NOT NULL DEFAULT '',
    failure_count BIGINT NOT NULL DEFAULT 0,
    pruned_at INTEGER,
    prune_reason TEXT NOT NULL DEFAULT '',
    UNIQUE (account_id, endpoint)
);
```

## Notes

- `device_id` is the stable browser-profile identifier supplied by
  `subscribePush`; it links the subscription to per-device preference tables.
  Empty values on legacy rows resolve to documented preference defaults until
  the next client sync/subscribe updates the row.
- `p256dh`/`auth` are the base64url subscription keys (RFC 8291).
- `vapid_key_id` records which keyring key was current when the subscription was
  stored. The sender signs with this key; empty/legacy rows use `vapid.current`.
  An unknown key tombstones the subscription with `key_missing`.
- `last_success_at` is the last accepted delivery (`2xx`).
- `fail_count` is the consecutive retryable-failure counter; `failure_count` is
  the lifetime counter used for diagnosis. `first_failure_at`,
  `last_failure_at`, `last_failure_status`, and `last_failure_reason` describe
  the current/last failure streak.
- One logical chat push is emitted per `(account_id, chat_id, message_id)` per
  active subscription/device; each device applies its own preferences and
  receives at most one delivery for that message. This prevents duplicate
  notifications for a multi-character account on one device.
- Device preference rows are retained when a subscription is deleted so
  re-enabling on the same browser keeps its settings.
- Retry schedule: 60 seconds, then hourly. A single message stops retrying after
  24 hours. A successful delivery clears `fail_count` and the failure streak.
- `pruned_at` / `prune_reason` tombstone a row on `404/410`, missing VAPID key,
  or sustained failure (7 days, minimum failures, healthy push domain).
  Tombstoned rows are never delivered. `subscribePush` clears the tombstone and
  reuses the row; `unsubscribePush` deletes it. Tombstones are purged after 90
  days.
- `push_delivery_daily` stores host/outcome/status counters for long-term
  provider-health diagnosis. It never stores endpoint paths or key material.
- Endpoint policy and DNS pinning run again at delivery time, so a subscription
  that later resolves to a private address is rejected and removed.
