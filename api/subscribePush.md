# `/api/subscribePush`

Registers a Web Push subscription for the caller's **account** (all its
characters). Idempotent per endpoint.

**Requires authentication.**

## Request

```json
{ "auth": { "username": "alice", "token": "..." }, "character_id": 12,
  "endpoint": "https://fcm.googleapis.com/...", "p256dh": "B...", "auth": "...",
  "send_test": false }
```

`send_test` is optional and defaults to `false`. Set it to `true` only for an
explicit first-time Enable action; app-load reconciliation, Refresh, and
service-worker rotation sync omit it so they never send test notifications.

## Success Response

```json
{ "status": "ok", "data": {
  "endpoint": "https://...",
  "subscribed": true,
  "test_queued": false
} }
```

`test_queued` is true when an asynchronous “Notifications set up.” test push was
enqueued for the new subscription. It is best-effort and is not a security or
endpoint-authenticity check.

## Endpoint Policy

The endpoint must be a public HTTPS URL:

- HTTPS only, port 443 only;
- no userinfo or fragment;
- no IP literal;
- non-empty path;
- DNS resolution must return only public addresses;
- the resolved address is pinned for delivery;
- endpoint length is capped.

In the test content root only, `http://127.0.0.1:<port>/...` and
`http://[::1]:<port>/...` are accepted when
`delivery.allow_insecure_test_endpoints` is true. The production deploy gate
rejects that flag.

Unknown public endpoints are allowed. A configurable standard-domain list
(FCM/Firefox/Apple/Windows and Chromium-based browsers) is used only to exempt
known push services from the per-endpoint-domain rate limiter. It is not an
admission allowlist.

## Error Responses

```json
{ "error": "invalid_subscription" }
{ "error": "account_not_found" }
{ "error": "too_many_subscriptions" }
{ "error": "rate_limited" }
```

- `invalid_subscription` — missing key material or an endpoint rejected by the
  policy.
- `too_many_subscriptions` — the account has reached
  `delivery.max_subscriptions_per_account`. Updating an existing endpoint remains
  allowed.
- `rate_limited` — the per-account/per-domain subscription bucket is exhausted.

## Notes

- The test notification is asynchronous and does not block the response.
- A test notification `201` only means the endpoint accepted the request. Any
  HTTP server can return that status.
- Delivery retries and rate-limit deferrals are internal; see
  `server/docs/web_push.md`.
