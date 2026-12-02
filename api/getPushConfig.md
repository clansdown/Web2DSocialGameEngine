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
- `public_key`/`key_id` are the current keyring entry. Existing subscriptions
  may still be signed with an older retained key until their next app-load
  re-subscribe. Generate keys with `tools/generate_vapid_keys.py`; rotate with
  `tools/rotate_vapid_keys.py`.
- Server config/content deploys run `tools/check_push_config.py --require-keys`
  and refuse missing/invalid keys. See `server/docs/web_push.md`.
