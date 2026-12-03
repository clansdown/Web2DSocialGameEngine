# push_account_preferences Table

Account-wide Web Push settings. Stored in `ravenest_chat`.

## Schema

```sql
CREATE TABLE push_account_preferences (
    account_id BIGINT PRIMARY KEY,
    include_body INTEGER NOT NULL DEFAULT 1,
    updated_at BIGINT NOT NULL DEFAULT 0
);
```

## Notes

- `include_body` controls whether chat message text is encrypted into push
  payloads. It defaults to true; a missing row means true.
- The setting applies to every character on the account. Per-character
  `push_preferences` still control eligibility.
- When false, the server sends the localized `push_body_hidden` body and skips
  push translation lookup/enqueue. It does not affect account notifications.
- Account-notification type toggles live in `push_notification_preferences`.
- `updated_at` is informational; a missing row is the default.
- Updated by `setPushPreferences`; returned by `getPushPreferences` as
  `include_body`.
