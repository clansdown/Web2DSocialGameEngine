# push_device_preferences Table

Per-device Web Push settings (account-wide for that device). Stored in
`ravenest_chat`.

## Schema

```sql
CREATE TABLE push_device_preferences (
    account_id BIGINT NOT NULL,
    device_id TEXT NOT NULL,
    include_body INTEGER NOT NULL DEFAULT 1,
    updated_at BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (account_id, device_id)
);
```

## Notes

- `device_id` is the stable browser-profile identifier sent by the client
  (stored in IndexedDB `ravenest_push` `meta`); it is scoped by `account_id`.
- `include_body` controls whether chat message text is encrypted into push
  payloads for this device. It defaults to true; a missing row means true.
- When false for a device, fan-out sends that device the localized
  `push_body_hidden` body and skips translation lookup/enqueue for it. Other
  devices of the same account may still receive previews.
- It does not affect account notifications.
- Account-notification type toggles live in `push_notification_preferences`.
- `updated_at` is informational; a missing row is the default.
- Updated by `setPushPreferences`; returned by `getPushPreferences` as
  `include_body`.
