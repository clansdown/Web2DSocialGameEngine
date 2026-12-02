# push_delivery_daily Table

Persistent daily delivery observations for Web Push health/statistics. Stored
in `ravenest_chat`.

## Schema

```sql
CREATE TABLE push_delivery_daily (
    day INTEGER NOT NULL,
    host TEXT NOT NULL,
    outcome TEXT NOT NULL,
    http_status INTEGER NOT NULL DEFAULT 0,
    attempts BIGINT NOT NULL DEFAULT 0,
    latency_ms_total BIGINT NOT NULL DEFAULT 0,
    last_seen_at BIGINT NOT NULL,
    PRIMARY KEY (day, host, outcome, http_status)
);
CREATE INDEX push_delivery_daily_day_idx ON push_delivery_daily (day);
```

## Notes

- `day` is the UTC epoch day (`epoch_seconds / 86400`).
- `host` is the validated push endpoint host. Endpoint paths, account ids,
  subscription keys, and message text are never stored.
- `outcome` is one of `ok`, `gone`, `retryable`, `policy_rejected`,
  `rate_limited`, `key_missing`, or `stale`.
- Rows are upserted per delivery attempt; `latency_ms_total` supports average
  latency reporting.
- Used by sustained-failure pruning to avoid mass-pruning subscriptions during a
  provider-wide outage. Retain for 180 days.
- Read-only operations query this table directly; no player API exposes it.
