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
    "group_mentions": false,
    "include_body": true,
    "notification_types": [
      {
        "kind": "moderation_action",
        "enabled": true,
        "label_text_id": "ui_settings_account_notify_moderation_action"
      },
      {
        "kind": "group_invite",
        "enabled": false,
        "label_text_id": "ui_settings_account_notify_group_invite"
      }
    ]
  }
}
```

## Notes

- `push_enabled`, `dm_from_friends`, and `group_mentions` are **per character**.
  `include_body` and `notification_types` are **account-wide**. Device Web Push
  subscriptions are account-wide; see `server/docs/web_push.md`.
- A character with no stored row gets the defaults: push on, DMs from friends
  on, group mentions off. `include_body` defaults on.
- `notification_types` is ordered by the server's canonical kind registry.
  Missing rows use the type default. `group_invite` and `friend_request` default
  off; the other account-notification kinds default on.
- Per-chat `notify_level` is separate: `all` overrides these preferences for
  that chat, `mentions` respects them, and `none` suppresses push.
- Preferences are read by `collect_eligible_push_recipients`; `push_enabled =
  false` suppresses all push for that character without unsubscribing the
  device. Another character on the same account may still make the account
  eligible.
- `getPushConfig` remains the endpoint for VAPID availability and the public
  key.
