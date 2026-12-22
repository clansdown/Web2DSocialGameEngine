# push_notification_preferences Table

Per-device, per-notification-kind Web Push controls. Stored in
`ravenest_chat`.

## Schema

```sql
CREATE TABLE push_notification_preferences (
    account_id BIGINT NOT NULL,
    device_id TEXT NOT NULL,
    kind TEXT NOT NULL,
    enabled INTEGER NOT NULL DEFAULT 1,
    updated_at BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (account_id, device_id, kind)
);
```

## Notes

- `kind` is a canonical kind from `staff::k_notification_kinds` in
  `server/staff/StaffTypes.hpp`.
- A missing row means the registry default. `group_invite` and `friend_request`
  default off; the other kinds default on.
- The setting is scoped to `(account_id, device_id)` and controls only
  account-notification push for that device. It does not affect inbox rows,
  per-character chat push eligibility, or the chat-only `include_body` preview
  policy.
- Account push for a device is suppressed only when every character on the
  account has `push_enabled = 0` on that device (or the kind is disabled).
- Updated by `setPushPreferences` under `notification_types`; returned by
  `getPushPreferences` as an ordered array.
