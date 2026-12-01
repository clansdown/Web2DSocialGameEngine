# TODO

Canonical backlog of actionable deferred work. Mark completed items with `[x]`
and prune them once the completion is recorded in the relevant docs or commit.

## Assarter

- [ ] **WD-1 — Par estimator.** Replace the current par formula with the
  “competent clear” model and score bands described in
  `docs/assarter_design.md`.
- [ ] **WD-2 — Spread weighting check.** Verify that plant spread is weighted
  by all adjacent weeds, not resolved as “strongest type wins.”
- [ ] **WD-3 — Ongoing board art review.** Verify that `map_1` reads correctly
  under non-4×4 generated boards (it has no grid lines). Add neutral or
  per-shape art only if the field does not read well.

## Chat Web Push

F1–F6, F9, F10, F11, and F16 are implemented: VAPID generation/validation,
the server-deploy gate, runtime disabled-state logging, the chat-mute push
filter, the account settings panel, the partial preference API,
permission-first enable, SSRF-safe endpoint admission, per-backend domain rate
limits, the asynchronous delivery pipeline, test notification, retry/backoff,
and delivery observability. F15's mock/async coverage is implemented; real
push-service compatibility remains open.

- [x] **F5 — Notification settings UI.** Account settings panel with device
  status, enable/disable/unsubscribe, DM/group preferences, the chat link, and
  the Chat all/mentions/none control.
- [x] **F6 — Push preference API completeness.** `getPushPreferences` and a
  true partial-update `setPushPreferences`.
- [ ] **F7 — Subscription lifecycle.** Re-register on app load, handle
  `pushsubscriptionchange`, and recover silently lost browser subscriptions.
- [ ] **F8 — VAPID key rotation.** Load the full keyring, select the signing key
  by `push_subscriptions.vapid_key_id`, or force a coordinated client
  re-subscribe. Do not rotate keys until this is implemented.
- [x] **F9 — Push endpoint hardening.** Public HTTPS SSRF checks, DNS pinning,
  subscription caps, per-endpoint-domain rate limits, standard-domain
  exemptions, and a test-mode loopback allowance. No default admission
  allowlist.
- [x] **F10 — Asynchronous push dispatch.** Bounded event/delivery/retry queues
  and worker pool; chat send never performs push network I/O.
- [x] **F11 — Permission request ordering.** Request `Notification.permission`
  before network/service-worker awaits so Safari/iOS keeps user activation.
- [ ] **F12 — Logout/device push cleanup.** Unsubscribe on logout or provide
  per-device management so shared devices stop receiving a previous account.
- [ ] **F13 — iOS/PWA support.** Add a web app manifest, icons, and display
  metadata; verify Web Push in an installed iOS Home Screen app.
- [ ] **F14 — Notification payload UX.** Replace hardcoded `"Ravenest"` with
  text-system/sender/chat titles, add icon/badge, and deep-link to the message
  rather than only the chat.
- [x] **F15 — Delivery logging/metrics and deterministic async coverage.**
  Structured dispatcher logs, counters, mock delay/status/410 modes, and
  poll-with-timeout assertions with no fixed sleeps.
- [ ] **F15b — Real push-service compatibility tests.** Exercise FCM, Mozilla
  autopush, Apple, and Windows push services outside the mock endpoint.
- [x] **F16 — Retry and stale-subscription cleanup.** `fail_count` drives
  backoff, success resets it, `404/410` prunes, and retryable failures retain
  the subscription until F7 re-registration exists.
- [ ] **F17 — Account-notification push.** Decide whether support replies,
  group invites, friend requests, and the notification inbox should also use
  Web Push.
- [ ] **F18 — Service-worker cache headers.** Ensure the Pages overlay always
  ships `_headers` with `no-cache` for `/sw.js`; the repo does not contain the
  overlay, and `install.sh` only warns when `SITE_OVERLAY` is unset.
- [ ] **F19 — Account-level push dedupe/mute aggregation.** `dispatch_push` is
  per character while subscriptions are per account. Multiple characters in one
  chat can produce duplicate pushes or bypass one character's mute through
  another unmuted membership. Update the mock test's exact-count assumption
  when this changes.
- [ ] **F20 — VAPID secret storage hardening.** `game/config/push.json` is
  deployed mode `0644` for container readability. Move the private key to a
  secret manager or tighten ownership/permissions without breaking uid 10001.
- [ ] **F21 — Multi-instance key verification.** Automate comparison of the
  selected VAPID public-key fingerprint across every backend instance; the
  current gate only validates the local config and deploy log.
- [ ] **F22 — Cryptographic keypair verification.** The checker validates
  structure and lengths, not that the public key matches the private scalar.
  Add a deep verification using OpenSSL/cryptography or make the generator the
  only supported writer with a verification manifest.
