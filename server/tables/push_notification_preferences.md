# push_notification_preferences Table

Account-wide per-notification-kind Web Push controls. Stored in
`ravenest_chat`.

## Schema

```sql
CREATE TABLE push_notification_preferences (
    account_id BIGINT NOT NULL,
    kind TEXT NOT NULL,
    enabled INTEGER NOT NULL DEFAULT 1,
    updated_at BIGINT NOT NULL DEFAULT 0,
    PRIMARY KEY (account_id, kind)
);
```

## Notes

- `kind` is a canonical kind from `staff::k_notification_kinds` in
  `server/staff/StaffTypes.hpp`.
- A missing row means the registry default. `group_invite` and `friend_request`
  default off; the other kinds default on.
- The setting is account-wide and controls only account-notification push. It
  does not affect inbox rows, per-character chat push eligibility, or the
  chat-only `include_body` preview policy.
- Account push is suppressed only when every character on the account has
  `push_preferences.push_enabled = 0`.
- Updated by `setPushPreferences` under `notification_types`; returned by
  `getPushPreferences` as an ordered array.
