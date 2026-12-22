# `/api/unsubscribePush`

Removes a Web Push subscription by endpoint for the caller's account.

**Requires authentication.**

## Request

```json
{ "auth": { "username": "alice", "token": "..." }, "character_id": 12,
  "endpoint": "https://fcm.googleapis.com/..." }
```

## Success Response

```json
{ "status": "ok", "data": { "endpoint": "https://...", "subscribed": false } }
```

## Notes

- Unsubscribing an endpoint that is not stored is a successful no-op.
- An empty endpoint returns `invalid_subscription`.
- This removes the account's server-side subscription row for that endpoint.
  Device-scoped preference rows are retained so re-enabling on the same browser
  keeps its settings. The browser subscription is normally cancelled by the
  account settings panel before this call; a stale row is harmless because the
  next delivery receives 404/410 and the server prunes it.
