# `/api/setPushPreferences`

Updates the character's Web Push notification preferences for one device.

**Requires authentication.**

## Request

```json
{ "auth": { "username": "alice", "token": "..." }, "character_id": 12,
  "device_id": "8f6d2a4c-3d0e-4b7b-9a55-4d0f3a1c2b10",
  "group_mentions": true,
  "notification_types": { "friend_request": true } }
```

All preference fields are optional. This is a partial update: omitted fields
keep their current values. `notification_types` is a partial map of canonical
notification kind to boolean.

## Success Response

```json
{
  "status": "ok",
  "data": {
    "push_enabled": true,
    "dm_from_friends": true,
    "group_mentions": true,
    "include_body": true,
    "notification_types": [
      {
        "kind": "friend_request",
        "enabled": true,
        "label_text_id": "ui_settings_account_notify_friend_request"
      }
    ]
  }
}
```

The response always contains the complete effective preference set.
All returned values are scoped to the request `(account_id, device_id)`;
`push_enabled`, `dm_from_friends`, and `group_mentions` are additionally per
character. Another device has independent values.

## Errors

- `character_required` — missing/unauthorized character.
- `device_id_required` — `device_id` omitted.
- `invalid_device_id` — `device_id` is not an 8–64 character value using
  letters, digits, `_`, or `-`.
- `unknown_field` — the body contains a key other than `character_id`, `auth`,
  `device_id`, `push_enabled`, `dm_from_friends`, `group_mentions`,
  `include_body`, or `notification_types`.
- `unknown_notification_type` — `notification_types` contains a kind outside the
  server registry.
- `invalid_push_preference` — a preference value or notification-type value is
  not a JSON boolean.

## Notes

- Defaults: push on, DMs from friends on, group mentions off, message previews
  on. Account-notification types default on except `group_invite` and
  `friend_request`.
- An empty patch writes nothing and returns the current effective values.
- `include_body = false` suppresses message text in push payloads for this
  device and skips push translation for that device's delivery; the notification
  still shows sender/chat. Other devices may still receive previews.
- Per-chat `notify_level` is separate: `all` overrides these preferences for
  that chat, `mentions` respects them, and `none` suppresses push.
- Preference updates never modify the browser's Web Push subscription. Use
  `/api/unsubscribePush` or the account settings panel to remove the device.
- Device subscriptions are account+endpoint; preferences are per device (plus
  character for the three chat eligibility toggles). Per-chat mute/notify level
  remains per character and shared across devices.
