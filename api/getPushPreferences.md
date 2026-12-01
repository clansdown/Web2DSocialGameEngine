# `/api/getPushPreferences`

Returns the character's effective Web Push notification preferences.

**Requires authentication.**

## Request

```json
{ "character_id": 12 }
```

## Success Response

```json
{
  "status": "ok",
  "data": {
    "push_enabled": true,
    "dm_from_friends": true,
    "group_mentions": false
  }
}
```

## Notes

- Preferences are **per character**. Device Web Push subscriptions are
  account-wide; see `server/docs/web_push.md`.
- A character with no stored row gets the defaults: push on, DMs from friends
  on, group mentions off.
- Per-chat `notify_level` is separate: `all` overrides these preferences for
  that chat, `mentions` respects them, and `none` suppresses push.
- Preferences are read by `dispatch_push`; `push_enabled = false` suppresses all
  push for that character without unsubscribing the device.
- `getPushConfig` remains the endpoint for VAPID availability and the public
  key.
