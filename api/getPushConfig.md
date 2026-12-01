# `/api/getPushConfig`

Returns the VAPID public key for Web Push subscription.

**Requires authentication.**

## Request

```json
{ "auth": { "username": "alice", "token": "..." }, "character_id": 12 }
```

## Success Response

```json
{ "status": "ok", "data": { "public_key": "B...", "enabled": true, "key_id": "dev" } }
```

## Notes

- `enabled` is false when no usable VAPID key is configured; the client then
  skips subscription.
- Keys come from the selected `vapid.current` entry in
  `game/config/push.json`. Generate them with `tools/generate_vapid_keys.py`.
- Server config/content deploys run `tools/check_push_config.py --require-keys`
  and refuse missing/invalid keys. See `server/docs/web_push.md`.
