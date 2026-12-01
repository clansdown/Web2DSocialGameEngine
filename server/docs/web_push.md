# Web Push (VAPID) Setup and Operations

Web Push sends chat notifications to subscribed browsers through the service
worker at `client/public/sw.js`. The server transport lives in
`server/chat/PushSender.cpp` (VAPID ES256 + RFC 8291 `aes128gcm`).

VAPID keys are deployment **secrets**. They live in the gitignored
`game/config/push.json` and must be identical on every backend instance.

## Config shape

```json
{
  "vapid": {
    "current": "prod",
    "keys": {
      "prod": {
        "public": "B...",
        "private": "..."
      }
    }
  },
  "sub": "mailto:ops@example.com",
  "default_ttl": 2419200
}
```

- `vapid.current` selects the key used for signing.
- `vapid.keys.<id>.public` is the uncompressed P-256 public key encoded as
  unpadded base64url (65 bytes).
- `vapid.keys.<id>.private` is the 32-byte private scalar encoded as unpadded
  base64url.
- `sub` is the VAPID contact URI (`mailto:` or `https://`).
- `default_ttl` is the push-service TTL in seconds.

Push is enabled when the selected key has valid, non-empty material and `sub`/
`default_ttl` are valid. Empty or malformed keys mean push is disabled; the
server logs that state at startup and on reload.

## Delivery config

The optional `delivery` block controls the asynchronous pipeline:

```json
{
  "delivery": {
    "queue_capacity": 1024,
    "worker_count": 2,
    "coalesce_high_water": 0.8,
    "max_event_age_seconds": 300,
    "max_attempts": 5,
    "backoff_seconds": [30, 120, 600, 1800, 3600],
    "request_timeout_ms": 5000,
    "max_deliveries_per_event": 512,
    "max_subscriptions_per_account": 20,
    "endpoint_max_length": 4096,
    "standard_push_domains": [
      "fcm.googleapis.com",
      "android.googleapis.com",
      "jmt17.google.com",
      "updates.push.services.mozilla.com",
      "push.services.mozilla.com",
      "updates-autopush.stage.mozaws.net",
      "updates-autopush.dev.mozaws.net",
      "*.notify.windows.com",
      "*.push.apple.com"
    ],
    "allow_insecure_test_endpoints": false,
    "rate_limit": {
      "subscription_global_refill_per_second": 0.2,
      "subscription_global_burst": 3,
      "subscription_account_refill_per_second": 0.2,
      "subscription_account_burst": 3,
      "delivery_overall_refill_per_second": 100,
      "delivery_overall_burst": 200,
      "delivery_global_refill_per_second": 20,
      "delivery_global_burst": 40,
      "delivery_account_refill_per_second": 2,
      "delivery_account_burst": 5,
      "retry_after_seconds": 30,
      "max_deferrals": 3,
      "map_capacity": 4096
    }
  }
}
```

Missing values use server defaults. Built-in standard domains are always present;
config entries are additive. The standard-domain list is a **rate-limit
exemption list**, not an admission allowlist: unknown public HTTPS endpoints
still work and receive the conservative per-domain limits. A process-wide
`delivery_overall_*` bucket still applies to every delivery, including standard
domains, as a worker-saturation safety valve.

The FCM family covers Chrome/Chromium, Edge Android, Opera, Brave, Vivaldi,
Samsung Internet, and Naver Whale. Mozilla autopush covers Firefox;
`*.push.apple.com` covers Safari/iOS browsers; `*.notify.windows.com` covers
Edge desktop. Unknown browser/self-hosted services remain usable and
rate-limited.

## Endpoint policy

`subscribePush` and every delivery attempt validate the endpoint:

- public HTTPS only, port 443 only;
- no userinfo, fragment, or IP literal;
- non-empty path;
- DNS resolution must return only public addresses;
- the chosen address is pinned with `CURLOPT_RESOLVE`;
- endpoint length and subscription count are capped.

Loopback HTTP is accepted only when `allow_insecure_test_endpoints` is true in a
test content root. The production deploy gate rejects that flag.

## Asynchronous delivery

`sendChatMessage` only enqueues an immutable event. A dedicated dispatcher
worker pool owns recipient resolution, translation lookup, endpoint policy,
rate limits, libcurl delivery, retries, and subscription outcome persistence.

Queue pressure coalesces pending non-mention events with the same chat, then
drops the oldest pending event if the queue is still full. Chat send never
blocks on push delivery. Events older than `max_event_age_seconds` are dropped
before fan-out. A single event is capped at `max_deliveries_per_event`; excess
subscription fan-out is logged and counted rather than exhausting workers.

Retryable failures use exponential backoff with jitter. `fail_count` increments
and is reset by a later `2xx`. `404/410` deletes the subscription immediately.
Retryable failures do not delete the row in this batch; automatic re-registration
is deferred to F7. Rate-limit deferrals do not change `fail_count`.

The test notification is a best-effort system push enqueued by `subscribePush`.
Its `201` only means the endpoint accepted the request; it is not an
authenticity or delivery guarantee.

## Generate keys

Run once on the build host from the repository root:

```bash
python3 tools/generate_vapid_keys.py \
  --config game/config/push.json \
  --key-id prod \
  --sub mailto:ops@example.com
```

The generator:

- creates a P-256 keypair with OpenSSL;
- writes the file atomically with mode `0600`;
- preserves other keyring entries;
- refuses to replace an existing selected key unless `--force` is passed;
- prints only the key id and a short public-key fingerprint. It never prints the
  private key.

For local development, use a distinct key id:

```bash
python3 tools/generate_vapid_keys.py \
  --config game/config/push.json \
  --key-id dev \
  --sub mailto:dev@localhost
```

Do not deploy development keys. Use a distinct production key id and keep the
development keypair out of the deployed content tree.

## Validate without generating

```bash
python3 tools/check_push_config.py --config game/config/push.json --require-keys
```

The checker validates the selected key, base64url decoding, key lengths, `sub`,
and `default_ttl`. It prints the key id and public-key fingerprint and never
prints private material.

Normal config linting also reports empty keys as warnings:

```bash
python3 tools/check_configs.py
```

## Deploy gate

`tools/install.sh` refuses a server deploy when the selected VAPID key is
missing or invalid. This covers:

- `tools/install.sh` full deploy
- `tools/push_server.sh`
- `tools/push_server_content.sh`
- `tools/push_config_files.sh`

The check runs in preflight, **before** the build, R2 upload, Pages publish, or
any remote write. Client-only and R2-only deploys do not require push keys.

If the check fails, generate keys with the command above and redeploy.

## Multiple backend servers

Every backend instance must use the same `push.json`:

- the public key is returned by `getPushConfig` through whichever instance the
  load balancer selects;
- the browser subscription is bound to that public key;
- a later message may be processed by a different instance;
- that instance must sign with the matching private key.

A mismatch produces intermittent push failures. The current sender uses only
`vapid.current` and ignores `push_subscriptions.vapid_key_id`; it cannot tolerate
mixed key versions. Until key rotation is implemented:

1. keep one stable keypair for all servers;
2. deploy the same `push.json` to every instance;
3. compare the `public_sha256` printed by the deploy check across servers;
4. do not rotate keys during a rolling deploy.

The shared PostgreSQL cluster stores subscriptions and preferences, so no push
stickiness is required. Only the keypair must be consistent.

`game/config/push.json` is gitignored. Do not force-add it. The deploy preflight
rejects a tracked `push.json`.

The content mirror uses `--chmod=F644` so the container user (`uid=10001`) can
read it. That means the private key is readable by users with access to the
content tree. Restrict host access accordingly. Moving VAPID secrets to a
secret manager is tracked separately in `TODO.md`.

## Runtime behavior

- `ChatService::initialize` and the config-reload callback call
  `PushSender::configure` and `PushDispatcher::configure`.
- `PushSender` logs `[Push] configured key_id=...` or a disabled reason.
- `PushDispatcher` logs queue/config/worker state, delivery outcomes, retries,
  prunes, and shutdown drops. It never logs message bodies or endpoint paths.
- `getPushConfig` returns `enabled: false` when the selected key is unusable.
- `getPushPreferences` returns effective per-character values (defaults when no
  row exists); `setPushPreferences` is a partial update.
- The account settings panel (`#/activity/settings`) owns device
  enable/disable/unsubscribe and the current character's push preferences.
- Chat mute (`chat_members.muted`) suppresses all push, including mentions.
- New chat memberships default to `notify_level='mentions'`; the Chat settings
  panel exposes All/Mentions/None, and `all` overrides the global DM/group
  preference for that chat.
- Wildlands never pushes.
- Minors never receive custom-message pushes; only safe catalog messages are
  eligible.
- Push bodies are translated to the recipient's display language using cached
  or queued translations.
- Per-domain rate limits are per backend process. Multiple instances multiply
  the effective global limit.

## Testing

```bash
bash tools/push_config_smoke.sh
bash tools/push_policy_test.sh
bash tools/push_sender_test.sh
bash tools/chat_smoke.sh
```

`chat_smoke.sh` uses a temporary content root and a throwaway VAPID keypair.
`chat_smoke.mjs` starts a local mock push endpoint, subscribes a test character,
and asserts that a muted chat sends zero pushes while an unmuted chat sends one
VAPID-encrypted request. It also verifies the asynchronous test notification,
unsafe-endpoint rejection, async send latency, retry, `410` pruning, preference
defaults, partial updates, push-enabled gating, and idempotent unsubscribe.

`tools/push_policy_test.sh` runs the focused C++ policy test for address
classification, standard-domain matching, test-mode loopback, and token buckets.
`tools/push_sender_test.sh` runs the standalone OpenSSL EC key import, RFC 8291
encryption, VAPID signing, and loopback POST transport test.

`tools/chat_smoke.sh` covers the config-based/mock path only; it does not test a
real browser push service. Real-service compatibility remains a TODO follow-up.
