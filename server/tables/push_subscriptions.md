# push_subscriptions Table

Web Push subscriptions, keyed on **account** (all characters of an account).
Stored in `ravenest_chat`.

## Schema

```sql
CREATE TABLE push_subscriptions (
    id TEXT PRIMARY KEY,
    account_id INTEGER NOT NULL,
    endpoint TEXT NOT NULL,
    p256dh TEXT NOT NULL,
    auth TEXT NOT NULL,
    vapid_key_id TEXT,
    created_at INTEGER NOT NULL,
    last_success_at INTEGER,
    fail_count INTEGER NOT NULL DEFAULT 0,
    UNIQUE (account_id, endpoint)
);
```

## Notes

- `p256dh`/`auth` are the base64url subscription keys (RFC 8291).
- `vapid_key_id` records which keyring key was current when the subscription was
  stored. The current sender still signs with `vapid.current`; full key rotation
  is deferred (`TODO.md` F8), so do not rotate keys during a rolling deploy.
- `last_success_at` is the last accepted delivery (`2xx`).
- `fail_count` is the number of consecutive retryable transport failures. A
  successful delivery resets it to 0. Rate-limit deferrals do not change it.
- A `404/410` response deletes the row. Retryable failures are not deleted in
  the current batch; they back off and are retried up to the configured limit.
  A later lifecycle pass (F7) will add automatic re-registration before
  retryable-failure pruning is enabled.
- Endpoint policy and DNS pinning run again at delivery time, so a subscription
  that later resolves to a private address is rejected and removed.
