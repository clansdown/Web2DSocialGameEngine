# push_device_character_preferences Table

Per-device, per-character Web Push chat eligibility preferences. Stored in
`ravenest_chat`.

## Schema

```sql
CREATE TABLE push_device_character_preferences (
    account_id BIGINT NOT NULL,
    device_id TEXT NOT NULL,
    character_id BIGINT NOT NULL,
    push_enabled INTEGER NOT NULL DEFAULT 1,
    dm_from_friends INTEGER NOT NULL DEFAULT 1,
    group_mentions INTEGER NOT NULL DEFAULT 0,
    updated_at BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (account_id, device_id, character_id)
);
```

## Notes

- Defaults: push on, DMs from friends on, group mentions **off**.
- Absence of a row is treated as the defaults.
- `push_enabled = 0` suppresses all chat push for that character on that device
  without unsubscribing the device. Another character on the same account/device
  may still make the account eligible for account notifications.
- `push_enabled = 0` on the current character/device is also treated by the
  client as an explicit opt-out that hides the Hub notifications-off icon and
  automatic prompt for that character/device.
- `setPushPreferences` is a partial update: omitted fields keep their stored
  (or default) values. `getPushPreferences` returns all three fields plus the
  device-scoped `include_body` from `push_device_preferences` and the ordered
  device-scoped `notification_types` from `push_notification_preferences`.
- Per-chat `notify_level` and chat mute remain global per character
  (`chat_members`) and are shared across devices.
