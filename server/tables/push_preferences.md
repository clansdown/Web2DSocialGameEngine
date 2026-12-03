# push_preferences Table

Per-character push preferences. Stored in `ravenest_chat`.

## Schema

```sql
CREATE TABLE push_preferences (
    character_id INTEGER PRIMARY KEY,
    push_enabled INTEGER NOT NULL DEFAULT 1,
    dm_from_friends INTEGER NOT NULL DEFAULT 1,
    group_mentions INTEGER NOT NULL DEFAULT 0
);
```

## Notes

- Defaults: push on, DMs from friends on, group mentions **off**.
- Absence of a row is treated as the defaults.
- `push_enabled = 0` suppresses all push for that character.
- `setPushPreferences` is a partial update: omitted fields keep their stored
  (or default) values. `getPushPreferences` returns all three per-character
  fields plus the account-wide `include_body` from
  `push_account_preferences` and the ordered account `notification_types` from
  `push_notification_preferences`.
- Account notifications use these rows only as an aggregate: at least one
  character with `push_enabled = 1` makes the account eligible.
