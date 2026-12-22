# `/api/getPushPreferences`

Returns the character's effective Web Push notification preferences for one device.

**Requires authentication.**

## Request

```json
{ "character_id": 12, "device_id": "8f6d2a4c-3d0e-4b7b-9a55-4d0f3a1c2b10" }
```

`device_id` is the stable browser-profile identifier created by the client and
sent with push preference and subscription calls.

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

- All returned values are scoped to **(account, device_id)**; `push_enabled`,
  `dm_from_friends`, and `group_mentions` are additionally **per character**.
  Another device (desktop vs mobile) has independent values. Device Web Push
  subscriptions are account+endpoint; see `server/docs/web_push.md`.
- A character with no stored row gets the defaults: push on, DMs from friends
  on, group mentions off. `include_body` defaults on.
- `notification_types` is ordered by the server's canonical kind registry.
  Missing rows use the type default. `group_invite` and `friend_request` default
  off; the other account-notification kinds default on.
- Per-chat `notify_level` and chat mute remain per character and are shared across
  devices: `all` overrides these preferences for that chat, `mentions` respects
  them, and `none` suppresses push.
- Preferences are read by the per-device delivery builders; `push_enabled =
  false` suppresses chat push for that character on that device without
  unsubscribing the device. Account notifications use an OR across the
  account's characters on that device.
- `getPushConfig` remains the endpoint for VAPID availability and the public
  key.

## Errors

- `character_required` — missing/unauthorized character.
- `device_id_required` — `device_id` omitted.
- `invalid_device_id` — `device_id` is not an 8–64 character value using
  letters, digits, `_`, or `-`.
