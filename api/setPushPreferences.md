# `/api/setPushPreferences`

Updates the character's Web Push notification preferences.

**Requires authentication.**

## Request

```json
{ "auth": { "username": "alice", "token": "..." }, "character_id": 12,
  "group_mentions": true }
```

All preference fields are optional. This is a partial update: omitted fields
keep their current values.

## Success Response

```json
{
  "status": "ok",
  "data": {
    "push_enabled": true,
    "dm_from_friends": true,
    "group_mentions": true
  }
}
```

The response always contains the complete effective preference set.

## Errors

- `character_required` — missing/unauthorized character.
- `unknown_field` — the body contains a key other than `character_id`, `auth`,
  `push_enabled`, `dm_from_friends`, or `group_mentions`.
- `invalid_push_preference` — a preference value is not a JSON boolean.

## Notes

- Defaults: push on, DMs from friends on, group mentions off.
- An empty patch writes nothing and returns the current effective values.
- Per-chat `notify_level` is separate: `all` overrides these preferences for
  that chat, `mentions` respects them, and `none` suppresses push.
- Preference updates never modify the browser's Web Push subscription. Use
  `/api/unsubscribePush` or the account settings panel to remove the device.
- Device subscriptions are account-wide; preferences are per character.
