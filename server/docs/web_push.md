# Web Push (VAPID) Setup and Operations

Web Push sends chat notifications to subscribed browsers through the service
worker at `client/public/sw.js`. The server transport lives in
`server/chat/PushSender.cpp` (VAPID ES256 + RFC 8291 `aes128gcm`).

VAPID keys are deployment **secrets**. They live in the gitignored
`game/config/push.json` and must be identical on every backend instance.

On iOS/iPadOS 16.4+, Web Push works only in a Home Screen web app. Players must
install Ravenest from Safari's Share → Add to Home Screen first. The install
manifest, guidance, and manual installed-app test procedure are documented in
`docs/pwa.md`. That iOS check remains a manual, unverified release step in this
environment.

## Config shape

```json
{
  "vapid": {
    "current": "prod_2026",
    "keys": {
      "prod_2026": {
        "public": "B...",
        "private": "...",
        "created_at": 1780000000,
        "retire_at": null
      },
      "prod_2025": {
        "public": "B...",
        "private": "...",
        "created_at": 1748000000,
        "retire_at": 1790000000
      }
    }
  },
  "sub": "mailto:ops@example.com",
  "default_ttl": 2419200,
  "notification": {
    "icon": "/images/ui/push/ravenest-notification-icon.png",
    "badge": "/images/ui/push/ravenest-notification-badge.png"
  }
}
```

- `vapid.current` selects the key used for new subscriptions and the fallback
  for subscriptions without a recorded key id.
- Each delivery signs with the subscription's `vapid_key_id`; an old key must be
  retained until its `retire_at`.
- `vapid.keys.<id>.public` is the uncompressed P-256 public key encoded as
  unpadded base64url (65 bytes).
- `vapid.keys.<id>.private` is the 32-byte private scalar encoded as unpadded
  base64url.
- `created_at` / `retire_at` are optional rotation metadata.
- `sub` is the VAPID contact URI (`mailto:` or `https://`).
- `default_ttl` is the push-service TTL in seconds.
- `notification.icon` / `notification.badge` are required for a production
  deploy. They may be an absolute `https://` image URL (recommended when assets
  live on the assets origin) or a root-relative `/images/...` path.

Push is enabled when the current key has valid, non-empty material and `sub`/
`default_ttl` are valid. Empty or malformed keys mean push is disabled; the
server logs that state at startup and on reload. `vapid.archived` is ignored at
runtime.

## Delivery config

The optional `delivery` block controls the asynchronous pipeline:

```json
{
  "delivery": {
    "queue_capacity": 1024,
    "worker_count": 2,
    "coalesce_high_water": 0.8,
    "max_event_age_seconds": 300,
    "max_attempts": 25,
    "max_delivery_age_seconds": 86400,
    "backoff_seconds": [60, 3600],
    "prune_after_seconds": 604800,
    "prune_min_failures": 12,
    "tombstone_retention_seconds": 7776000,
    "domain_health_window_seconds": 86400,
    "domain_health_min_samples": 20,
    "domain_health_max_failure_rate": 0.5,
    "prune_check_interval_seconds": 3600,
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

## Account-level fan-out and per-device preferences

Eligibility is evaluated **per character and per subscription/device**. Chat
membership, chat-mute, person-mute, blocks, notify level, minor visibility,
friend/mention relationships, and mention rules are evaluated per character
first. Each active `push_subscriptions` row carries the browser profile's
`device_id`; its device-scoped preference rows (`push_device_preferences`,
`push_device_character_preferences`) are then applied before building that
device's delivery.

- Supported preferences are scoped to `(account_id, device_id)`, plus
  `character_id` for `push_enabled`, `dm_from_friends`, and `group_mentions`.
  Missing rows mean documented defaults (`push_enabled=true`,
  `dm_from_friends=true`, `group_mentions=false`, `include_body=true`).
- Per-device preferences are independent: changing a toggle on desktop does not
  affect mobile. Per-chat `notify_level` and chat mute remain character-wide
  (`chat_members`) and apply across every device.
- The aggregation key remains per account/device/message: one chat message
  produces at most one delivery per active subscription (device), even when
  multiple characters of one account are eligible on that device.
- A muted or `push_enabled=false` character on a device is absent from that
  device's candidate list: it cannot veto another eligible character, and a
  mention does not override that character's mute.
- The representative character is chosen deterministically **per device**:
  prefer a character for whom the source language is enabled, then the lowest
  character id. Title/body/translation are resolved per representative/device.
- `include_body` is per device (`push_device_preferences.include_body`, default
  true). It controls only preview text; it does not change eligibility. When
  false for a device, that device receives the localized `push_body_hidden`
  body and skips push translation; other devices may still receive previews.
  The dispatcher records collapsed recipients in `recipients_collapsed`.

Preferences are resolved at fan-out/build time. Queued deliveries and retries
keep that immutable snapshot (so toggling a preference does not cancel an
already-queued retry); unsubscribing or pruning a subscription still suppresses
queued deliveries via the liveness check.

### Account notifications

Every `ravenest_staff.notifications` row may also generate one account Web Push.
`StaffActionEngine::notify_account` creates the row and enqueues an
`account_push_event`; the dispatcher resolves the account language, per-kind
preference, character eligibility, and subscriptions.

- The kind registry in `server/staff/StaffTypes.hpp` owns the title text id,
  Settings label, and default. `group_invite` and `friend_request` default off;
  the other kinds default on.
- For each active subscription/device, account push is eligible when that
  device's per-kind preference is enabled and at least one character of the
  account has `push_enabled = 1` on that device. Missing preference rows mean
  enabled/defaults. Per-character chat preferences do not otherwise veto another
  character.
- `push_notification_preferences` stores per-device per-kind overrides
  `(account_id, device_id, kind)`. The `include_body` chat preview policy does
  not apply to account notifications (`preview_enabled` stays true).
- One inbox item produces one push per eligible device (`tag =
  notification_id`) and does not aggregate or replace another item.
- Support replies and staff-created tickets push generic copy. They never
  contain the ticket subject or body. Player messages to staff create no
  notifications and no pushes.
- Group invites and friend requests are inbox kinds and push types. Their text
  uses safe display names.
- Titles and bodies are resolved server-side through `TextManager` in the
  account language, with English fallback. `text_args` are substituted before
  delivery; no text key or hard-coded English title is sent to the player.
- Notification routes become `/#/activity/...`; an empty route opens the hub.

### Payload

The encrypted payload is a JSON envelope:

```json
{
  "title": "Alys",
  "body": "hello",
  "summary": "{count} new messages",
  "more_suffix": "(+{count})",
  "icon": "/images/ui/push/ravenest-notification-icon.png",
  "badge": "/images/ui/push/ravenest-notification-badge.png",
  "chat_id": "c_abc123",
  "message_id": "m_def456",
  "message_seq": 42,
  "timestamp": 1780000000000,
  "preview_enabled": true,
  "url": "/#/activity/chat/c_abc123/message/m_def456?seq=42"
}
```

`character_id` is never serialized. Direct chats use the sender's
viewer-relative display name (safe name for minors). Group chats use the chat
name; barony/dukedom chats use the same viewer-relative projection as the chat
list, so a minor never receives the custom honor name. An empty chat title falls
back to the text id `push_title_fallback` in the account language.

Account-notification payloads add `notification_id`, `notification_kind`, and
`tag`. They omit `chat_id`, `message_id`, and aggregation fields. The service
worker uses `tag` (the notification id) and does not aggregate account items.

When `include_body` is false for a device, that device's `body` is the localized
`push_body_hidden` text, `preview_enabled` is false, and no message text is
encrypted or translated for that device's push.

The service worker keeps one notification per chat (`tag = chat_id`). It reads
the existing notification count, increments it, and formats either the latest
preview plus `more_suffix` or the localized `summary`. Dismissing or clicking
the notification resets the local count. The click opens the exact message;
`message_seq` lets the chat load a page around the target. The notification
includes the configured icon and badge.

Retryable failures use a 60-second first retry, then hourly retries, with jitter.
A specific message stops retrying after `max_delivery_age_seconds` (24 hours), so
a recovered endpoint never receives a week-old notification. `fail_count` and
`failure_count` increment and are reset by a later `2xx`.

A subscription is tombstoned, not deleted, when an endpoint returns a permanent
result (`404/410` / invalid subscription), when its recorded VAPID key is
missing, or after sustained failure. Tombstone requirements are deliberately
conservative: at least `prune_after_seconds` (7 days) since the first failure,
at least `prune_min_failures`, and a push host that is not itself degraded. A
domain-wide provider outage therefore does not mass-prune healthy subscriptions.
`subscribePush` clears the tombstone and reuses the row.

Daily `push_delivery_daily` rows record host, outcome, HTTP status, attempt
count, and latency. They never store endpoint paths, subscription keys, account
ids, or message text. Use them to distinguish a dead endpoint from a bad push
backend; prune checks consult the same data. Tombstones are purged after 90 days.
Rate-limit deferrals do not change `fail_count`.

The test notification is a best-effort system push enqueued by `subscribePush`.
Its `201` only means the endpoint accepted the request; it is not an
authenticity or delivery guarantee. `subscribePush` sends it only when
`send_test` is true; app-load reconciliation, Refresh, the Hub notification
prompt, and service-worker rotation sync send false.

## Subscription lifecycle (F7)

Device-local push state lives in IndexedDB `ravenest_push` (version 1):

- `accounts`: per-account opt-in markers, keyed by `account_id`;
- `pending`: the newest subscription created by `pushsubscriptionchange`;
- `meta`:
  - `vapid_public_key`: cached key used by the service worker;
  - `device_id`: stable per-browser-profile id used to scope server
    preferences/subscriptions;
  - `push_prompt:<account_id>`: JSON prompt/opt-out record
    (`auto_prompt_shown_at_ms`, `dismissed_at_ms`, `opt_out_at_ms`,
    `device_id`, `updated_at_ms`).

App load, after authentication and character selection:

1. reads the account marker; no marker means no work;
2. requires `Notification.permission === "granted"`;
3. reads the current server push config and creates/reads the device id;
4. consumes a pending SW subscription, or reads the browser subscription;
5. compares `PushSubscription.options.applicationServerKey` with the server
   public key;
6. attempts one replacement on mismatch;
7. upserts the endpoint with the device id and `send_test:false` and refreshes
   the marker.

App-load sync never prompts, never creates a subscription from zero, and never
sends a test notification. If a marker exists but no usable browser subscription
remains, the hub Settings button gets a generic attention dot and the Settings
panel explains how to refresh.

### Hub prompt and notifications-off icon

The client's shared `push_hub` state derives one of `loading`, `enabled`,
`off_available`, or `hidden` from browser support, server push config,
`Notification.permission`, account marker/status, local prompt/opt-out record,
and the current character's per-device `push_enabled`:

- **Automatic prompt**: on the Hub route with no blocking overlay/tour/dialog,
  a first-time `off_available` account/device gets a one-time in-app Enable /
  Not now dialog. `claim_push_auto_prompt` atomically records
  `auto_prompt_shown_at_ms` across tabs; a reload mid-dialog does not reopen it.
  Enable requests browser permission inside the click (preloaded device id and
  config, no await before `requestPermission`) and subscribes with
  `send_test:false`. Not now records `dismissed_at_ms` and suppresses future
  automatic prompts but keeps the icon.
- **Hub off icon**: an unobtrusive muted-bell button appears in the Hub utility
  row only when `off_available` and not explicitly opted out. It opens the same
  dialog. Category toggles (`notification_types`) and `include_body` do not
  affect the icon.
- **Explicit opt-out**: Settings Disable records `opt_out_at_ms` and removes
  that account's server row/marker; the icon and auto prompt stay hidden until
  manual Enable clears the opt-out. Per-character/device `push_enabled=false`
  also hides the icon/prompt for that character/device. Browser
  permission `denied`, unsupported browsers, and server-disabled push hide both.

The service worker handles `pushsubscriptionchange`: it stores the new
subscription (or recreates it from the cached VAPID key) in `pending` and
messages open clients. The page performs the authenticated server call using
the device id from `meta`, so per-device preferences survive rotation.

Logout does **not** unsubscribe or delete server rows or local decisions. The
account marker, prompt record, and server subscription survive so the same
account can resume silently. Settings Disable is device/account-scoped: it
removes only that account's endpoint row(s) on this browser and marker; the
browser subscription is cancelled only when no account marker remains on the
device. Device preference rows are retained.

Silent sync is best-effort. Transient network/rate-limit failures are not
attention states; they retry on the next app load. Permission `denied`/`default`
and a server-disabled push configuration are also not attention states.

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

The checker validates **every active keyring entry**, base64url decoding, key
lengths, the P-256 point, the private scalar, and that the public key matches
the private scalar. It also validates `sub`, `default_ttl`, and the inert
`vapid.archived` shape. It prints the current key id and public-key fingerprint
and never prints private material.

Normal config linting checks active-entry structure and the archive shape, but
does not run OpenSSL or prove keypairs. That is deliberate: the normal linter
stays cheap and dependency-light, while the deploy gate is the hard correctness
check.

```bash
python3 tools/check_configs.py
```

## Deploy gate

`tools/install.sh` refuses a server deploy when any active VAPID key is
missing, malformed, or mismatched, or the required notification icon/badge is
absent. This covers:

- `tools/install.sh` full deploy
- `tools/push_server.sh`
- `tools/push_server_content.sh`
- `tools/push_config_files.sh`

The check runs in preflight, **before** the build, R2 upload, Pages publish, or
any remote write. Client-only and R2-only deploys do not require push keys.

A mismatch is an unrecoverable key identity: browsers subscribed to the
configured public key cannot be served by a different private scalar. The gate
therefore reports the exact repair command instead of asking for a new key
generation:

```bash
python3 tools/generate_vapid_keys.py --config game/config/push.json --repair
```

`--repair` moves invalid active entries into `vapid.archived`, generates a new
current keypair under a new key id when needed, and writes the config
atomically. The gate itself never mutates `push.json`.

If the failure is instead a missing/empty initial key, the checker prints the
normal generator command. If the archive itself is malformed, repair refuses;
fix the archive manually and rerun.

## Invalid keys and the archive

`vapid.archived` is an inert array inside `push.json`. The server never reads
it; only `vapid.keys` is loaded and signed with. Each record carries:

- `key_id`
- `public` and/or `private`, but only when that field is individually valid
- `reason` (`public_private_mismatch`, `invalid_public`, `invalid_private`,
  `invalid_keypair`, `partial_keypair`, or `archived_key_id_reused`)
- `archived_at`, plus `created_at` / `retire_at` when present

A mismatched pair preserves both fields because each field is individually
valid. A partial or malformed entry preserves only its valid field. Archive
records may share a key id if an archived id was later reused and archived
again; an active key id may never appear in the archive.

Repair behavior:

- Valid active keys stay in `vapid.keys`.
- Invalid active keys move to `vapid.archived`.
- If `vapid.current` is invalid or missing, a fresh keypair is generated under
  a new id (`<old>_recovered_<UTC>` unless `--key-id` is supplied). The old id
  is never reused.
- Valid retired keys keep their `retire_at` and stay active.
- `--repair --dry-run` prints a summary and does not write.

No automatic archive pruning exists. Archived private material remains part of
the secret config file; remove archive records explicitly if they are no longer
wanted.

## Multiple backend servers

Every backend instance must use the same `push.json`:

- the public key is returned by `getPushConfig` through whichever instance the
  load balancer selects;
- the browser subscription is bound to that public key;
- a later message may be processed by a different instance;
- that instance must sign with the matching private key.

A mismatch produces intermittent push failures. The sender loads the whole
keyring and signs with each subscription's recorded `vapid_key_id`, so mixed key
versions are supported during rotation.

Rotation procedure:

1. Normal rotation refuses to run while any active key is invalid. Run
   `python3 tools/generate_vapid_keys.py --repair` first; rotation prints that
   command and exits without writing.
2. Run `python3 tools/rotate_vapid_keys.py --key-id prod_<year>`. It adds the new
   key, sets `vapid.current`, and sets the previous key's `retire_at` six months
   ahead.
3. Deploy the same `push.json` to every backend instance.
4. Existing subscriptions keep receiving on the old key; clients migrate on the
   next app load through F7's key-drift check.
5. After the grace period, run `--prune-retired` and deploy. Inactive clients
   re-subscribe on their next app load.

For a leaked key, use `--leak --key-id prod_emergency`: old keys are deleted
rather than archived, old subscriptions tombstone with `key_missing`, and
clients re-subscribe on their next app load.

The shared PostgreSQL cluster stores subscriptions and preferences, so no push
stickiness is required. Only the keypair must be consistent.

`game/config/push.json` is gitignored. Do not force-add it. The deploy preflight
rejects a tracked `push.json`.

The content mirror uses `--chmod=F644` so the container user (`uid=10001`) can
read it. That means the private key is readable by users with access to the
content tree. Restrict host access accordingly. There is intentionally no vault
integration; a deployment that wants stronger isolation should provide its own.
The server also accepts:

- `RAVENEST_PUSH_CONFIG_JSON` — inline JSON (highest precedence);
- `RAVENEST_PUSH_CONFIG_PATH` — an alternate config file path.

A file source is re-read on SIGHUP. Environment changes require a process
restart.

## Runtime behavior

- `ChatService::initialize` and the config-reload callback call
  `PushSender::configure` and `PushDispatcher::configure`.
- `PushSender` logs `[Push] configured key_id=...` or a disabled reason.
- `PushDispatcher` logs queue/config/worker state, delivery outcomes, retries,
  prunes, and shutdown drops. It never logs message bodies or endpoint paths.
- `getPushConfig` returns `enabled: false` when the current key is unusable.
- `vapid.archived` is never loaded or signed with.
- `getPushPreferences` returns effective per-device values (plus character for
  the three chat eligibility fields; defaults when no row exists);
  `setPushPreferences` is a partial update scoped by `device_id`.
- The account settings panel (`#/activity/settings`) owns device
  enable/disable/unsubscribe and the current device's push preferences. The Hub
  prompt/off icon is the proactive discovery path; category toggles do not hide
  the Hub icon.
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

`push_config_smoke.sh` generates throwaway P-256 pairs and covers deep
verification, current and grace-key mismatches, partial entries, archive
collisions, malformed archives, repair idempotence, dry-run redaction, rotation
refusal, and leak rotation. `chat_smoke.sh` uses a temporary content root and a
throwaway VAPID keypair.
`chat_smoke.mjs` starts a local mock push endpoint, subscribes a test character,
and asserts that a muted chat sends zero pushes while an unmuted chat sends one
VAPID-encrypted request. It also verifies the asynchronous test notification,
`send_test:false` skipping the test ping, unsafe-endpoint rejection, async send
latency, retry, `410` pruning, per-device preference defaults/isolation,
partial updates, `device_id` validation, push-enabled gating per device,
idempotent unsubscribe, and account-notification delivery for friend/group
invitations.

F7 browser lifecycle and Hub prompt behavior have no automated browser harness.
Verify manually: first Hub visit opens the one-time prompt, Enable requests
permission inside the click and subscribes with `send_test:false`, Not now
keeps the icon without repeating the auto prompt, Settings Disable hides the
icon and does not re-prompt, manual Enable clears the opt-out; two devices hold
independent settings and previews; category toggles do not affect the icon;
per-chat mute stays global per character; enabling push and checking IndexedDB
`ravenest_push` marker/device_id/prompt records; reload confirms silent
`subscribePush` with `send_test:false`; logout does not unsubscribe; account
switch evaluates the new account; `pushsubscriptionchange` consumes the pending
record preserving device id; VAPID key change does one replacement and shows
the Settings attention dot.

`tools/push_policy_test.sh` runs the focused C++ policy test for address
classification, standard-domain matching, test-mode loopback, and token buckets.
`tools/push_sender_test.sh` runs the standalone OpenSSL EC key import, RFC 8291
encryption, VAPID signing, and loopback POST transport test.

`tools/chat_smoke.sh` covers the config-based/mock path only. Real push services
are intentionally not tested without an advertised sandbox: Web Push is
standardized by RFC 8030/8291/8292, and unsolicited tests against FCM, Mozilla,
Apple, or Windows endpoints would be discourteous. Use the mock transport and
the RFC/VAPID sender test instead.

`node tools/push_sw_test.mjs` covers notification aggregation/preview formatting
and the generic account-notification data shape. `node tools/push_hub_status_test.mjs`
covers the pure Hub prompt/off-icon precedence matrix (enabled, dismissed,
opted out, character disabled, denied, unsupported, server disabled, repair). `bash
tools/notification_text_test.sh` covers argument substitution, route/url
mapping, body overrides, and the kind registry. `bash
tools/check_pages_headers.sh` covers the always-revalidate Pages contract.
