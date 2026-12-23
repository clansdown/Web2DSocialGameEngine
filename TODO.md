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
- [ ] **WD-4 — Assarter tour/codex translations.** Run the offline translation
  pipeline for the new `tour_wd_*` text and the corrected plant/tool codex
  entries. The English retone (combat vocabulary removed, per-file `.meta`
  context added) makes every touched English file stale.
- [ ] **WD-5 — Baron-level rock policy.** Wildlands levels 10–25
  (`great_wildlands_marche.json`) set no `rock_probability`, so they inherit the
  board default `0.08`. Decide whether baron levels should keep that default or
  author per-level values.
- [ ] **WD-6 — Sickle chirality after mirror removal.** Tool sprites now rotate
  instead of mirroring. Verify in-game that the sickle, scythe, billhook, axe,
  and mattock read correctly from both sides of a cell; fix the art or the arc
  `facing` if a tool looks back-handed.

## Auth

- [ ] **AUTH-1 — WebSocket and legacy-avatar token refresh.** REST requests now
  all use `authenticatedPost`, but `client/src/combat/CombatNetClient.ts`
  sends `getSessionToken()` in the first `/ws/combat` auth frame without forcing
  a refresh before connect/reconnect, and `with_avatar_auth` still appends the
  query token for legacy bare `/api/avatar/<id>` URLs. Handle an expired token
  there (refresh before auth/retry) or document the deferred path.

## Chat Web Push

F1–F14, F16, F16b, F17, F18, F19, F20, and F22 are implemented: VAPID
generation/validation, the server-deploy gate, runtime disabled-state logging,
the chat-mute push filter, the account settings panel, the partial preference
API, permission-first enable, subscription lifecycle/re-registration,
account-scoped device disable, SSRF-safe endpoint admission, per-backend domain
rate limits, the asynchronous delivery pipeline, test notification,
retry/backoff, delivery observability, account-level dedupe, the JSON push
envelope, preview/aggregation/anchor UX, account-notification push, tombstone/
stats pruning, rotation, deep keypair verification with invalid-key archiving,
PWA installation and install guidance, and always-revalidate Pages headers.
Installed iOS Home Screen Web Push remains a documented manual release check
because no iOS device is available here. F15b and F21 are intentionally
deferred.

- [x] **F5 — Notification settings UI.** Account settings panel with device
  status, enable/disable/unsubscribe, DM/group preferences, the chat link, and
  the Chat all/mentions/none control.
- [x] **F6 — Push preference API completeness.** `getPushPreferences` and a
  true partial-update `setPushPreferences`.
- [x] **F7 — Subscription lifecycle.** Device-local account markers, app-load
  re-registration, `pushsubscriptionchange` capture, key-drift replacement, and
  account-scoped disable. Logout is a push no-op.
- [x] **F8 — VAPID key rotation.** Full keyring loading, per-subscription
  `vapid_key_id` signing, 6-month grace, automatic client re-subscribe, and a
  leak path. Rotation is driven by `tools/rotate_vapid_keys.py`.
- [x] **F9 — Push endpoint hardening.** Public HTTPS SSRF checks, DNS pinning,
  subscription caps, per-endpoint-domain rate limits, standard-domain
  exemptions, and a test-mode loopback allowance. No default admission
  allowlist.
- [x] **F10 — Asynchronous push dispatch.** Bounded event/delivery/retry queues
  and worker pool; chat send never performs push network I/O.
- [x] **F11 — Permission request ordering.** Request `Notification.permission`
  before network/service-worker awaits so Safari/iOS keeps user activation.
- [x] **F12 — Per-device account management.** Satisfied by the F7 account-scoped
  Settings Disable path: it removes the current account's server row and marker
  and cancels the browser subscription only when no account marker remains.
  Cross-account removal on a shared device is intentionally not supported;
  removing another account requires logging in as that account.
- [x] **F13 — iOS/PWA support.** Web app manifest, generated icons, Pages
  headers/checks, Hub/Settings install guidance, and startup push-worker
  registration are implemented. The installed iOS Home Screen install/Web Push
  procedure is documented in `docs/pwa.md` as a manual release check; no iOS
  device is available here.
- [x] **F14 — Notification payload UX.** Account-wide preview toggle (default
  on), configurable icon/badge, localized per-chat aggregation, exact message
  anchors, and SW/server tests.
- [x] **F15 — Delivery logging/metrics and deterministic async coverage.**
  Structured dispatcher logs, counters, mock delay/status/410 modes, and
  poll-with-timeout assertions with no fixed sleeps.
- [x] **F15b — Real push-service compatibility tests.** Closed as intentionally
  not pursued: no unsolicited real-endpoint tests. Keep mock/RFC/VAPID coverage;
  revisit only if a provider advertises a sandbox.
- [x] **F16 — Retry and stale-subscription cleanup.** `fail_count` drives
  backoff, success resets it, `404/410` prunes, and retryable failures retain
  the subscription until F7 re-registration exists.
- [x] **F16b — Retryable-failure pruning.** 60-second then hourly retries, a
  24-hour per-message cap, 7-day/domain-aware sustained-failure tombstones,
  fast re-registration, and persistent daily delivery statistics.
- [x] **F17 — Account-notification push.** Inbox notifications push per type
  with account-level controls; support replies/tickets use generic copy,
  player-to-staff messages never push, and group/friend invites are inbox kinds.
  Exact routes, localization, and tests are documented in `server/docs/web_push.md`.
- [x] **F18 — Service-worker cache headers.** `client/public/_headers` ships
  `Cache-Control: no-cache` for `/sw.js` and HTML; the Pages preflight validates
  it. `SITE_OVERLAY` remains optional for deployment-specific files.
- [x] **F19 — Account-level push dedupe/mute aggregation.** Eligibility stays
  per character; one logical push is emitted per account/chat/message and fanned
  out to every account endpoint. Mute remains per character, so a muted character
  does not veto another eligible character and a mention never overrides mute.
  The payload is now a JSON envelope with chat/sender title, message id, and URL.
- [x] **F20 — VAPID secret storage hardening.** File-first `push.json` with
  optional `RAVENEST_PUSH_CONFIG_JSON` / `RAVENEST_PUSH_CONFIG_PATH` overrides;
  no vault. File permissions remain the deployer's responsibility.
- [ ] **F21 — Multi-instance key verification.** Deferred. `.deploy` and the
  deploy script are authoritative for the current single-backend deployment;
  revisit if a real multi-instance fleet is added.
- [x] **F22 — Cryptographic keypair verification.** The deploy gate deep-verifies
  every active P-256 keypair with OpenSSL, archives invalid entries under
  `vapid.archived`, and generates a fresh current key under a new id via
  `generate_vapid_keys.py --repair`. Secret-safe dry runs, rotation guards, and
  malformed-archive handling are covered by `tools/push_config_smoke.sh` and
  documented in `server/docs/web_push.md`.
