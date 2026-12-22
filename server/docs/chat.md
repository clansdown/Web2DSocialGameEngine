# Chat System

Server-authoritative chat for Ravenest Build and Battle. Five chat types —
`direct` (DM), `group`, `barony`, `dukedom` (schema-only for now) and
`wildlands` — with per-character membership, aggregate polling, integrated
translation, Web Push, and admin identity locks.

The full design rationale lives in the build plan; this file is the living
architecture reference. Config files are documented in `AGENTS.md`; the SQL
tables each have a doc under `server/tables/`.

## Storage

Chat lives in its **own PostgreSQL database** (`ravenest_chat`), independent of `ravenest_game`.
There are **no cross-database foreign keys** — character/chat ids are plain
integers. `Database::getInstance().chatDB()` is the handle; `initializeChatDB()`
creates the schema.

Cross-cutting primitives:

- **`seq`** — per-chat monotonic position (pagination/read state).
- **`change_id`** — a global monotonic counter (`change_counter`). Every mutated
  row is stamped, so one integer cursor detects updates across all tables.
  Deletes are **tombstones** (`messages.deleted_at`).
- **`character_relation_counts`** — fast path: when a character has zero
  block/mute relationships, unread/poll filtering skips per-member checks.

## Membership

- **Direct** — canonical `direct_key = "<min_id>:<max_id>"`; created eagerly on
  friendship, lazily on first open. Blocking either way prevents a DM.
- **Group** — owner + moderators; invite must be accepted; max
  `group_max_members`; owner-only rename with a rolling 24h cooldown; transfer
  demotes the old owner to moderator; an owner who leaves hands off to the
  latest poster (or the longest-standing member), else the group is archived.
  A per-group `members_can_invite` toggle lets any member invite.
- **Barony** — materialized from `baronies`/`barony_members` at startup
  (`ChatService::reconcile_alliances`) and on game events
  (`sync_barony_chat`). Owner = `baron_character_id ?? owner_character_id`.
- **Dukedom** — schema/type only; no membership until the game has dukedoms.
- **Wildlands** — one global chat, open to everyone; never materialized and
  never part of `pollChats` (its own `pollWildlands`, no badge, no push).

## Minor visibility and safe content

Chat follows `docs/minor_content_visibility.md`:

- A minor sees only messages with `safe_message_id` (plus server system
  messages). Custom messages are omitted entirely — no placeholder, unread
  count, preview, mention, bookmark, or push.
- A minor authors only a `safe_message_id` and, optionally, a `minor_safe`
  GIF id. `body` from a minor is rejected with
  `minor_custom_content_forbidden`.
- `getChats`/`pollChats` resolve names/avatars and last-message previews through
  the viewer context. Group chats are adult-only: minors neither see them nor
  receive their invites.
- Reactions and GIFs are server catalog ids. The legacy `message_reactions.emoji`
  column stores the reaction id; arbitrary emoji are rejected.
- Barony chat titles come from the barony's safe/custom identity, never from
  the raw `chats.name` column.
- Hidden custom messages do not create an unread badge because
  `apply_unread` / `collect_chat_push_candidates` use the same visibility
  decision.
- `requestTranslations` ignores safe messages (server text) and custom messages
  for a minor viewer.

## Endpoints

All POST JSON under `/api/*`, `{status:"ok", data:{...}}` / `{error:"..."}`.
Per-endpoint docs live in `api/`.

| Area | Endpoints |
|---|---|
| Core | `getChats`, `getChatMessages`, `pollChats`, `pollWildlands`, `sendChatMessage`, `editChatMessage`, `deleteChatMessage`, `markChatRead`, `setChatSettings`, `openDirectChat`, `searchChatCharacters` |
| Translation | `requestTranslations`, `getChatLanguagePrefs`, `setChatLanguagePref` |
| Reactions/bookmarks | `addChatReaction`, `removeChatReaction`, `addChatBookmark`, `removeChatBookmark`, `getChatBookmarks` |
| Social | `sendFriendRequest`, `acceptFriendRequest`, `declineFriendRequest`, `unfriend`, `blockUser`, `unblockUser`, `muteCharacter`, `unmuteCharacter`, `getFriends` |
| Groups | `createGroupChat`, `inviteToGroup`, `acceptGroupInvite`, `declineGroupInvite`, `leaveChat`, `transferGroupOwnership`, `setGroupModerator`, `kickMember`, `renameGroup`, `setGroupInvitePolicy` |
| Moderation | `banFromChat`, `unbanFromChat`, `getModerationLog` |
| Presence | `chatHeartbeat`, `getFriendPresence`, `setChatTyping` |
| Push | `getPushConfig`, `getPushPreferences`, `subscribePush`, `unsubscribePush`, `setPushPreferences` |
| Staff | `staffGetIdentityHistory`, `staffLockIdentity`, `staffSearchChats` (see `api/staff.md`) |

## Polling protocol

`pollChats { character_id, cursor, lang }` returns typed delta collections:
`chats`, `memberships` (my rows), `members`, `messages`, `translations`,
`friend_events`, `invites`, `bans`, `characters`. Rows with
`change_id > cursor` are returned (capped); `cursor` advances to the max
applied. A fresh device calls `getChats` for the baseline cursor and then polls
forward; history is fetched only via `getChatMessages`.

`pollWildlands` uses the same envelope for the single wildlands chat.

The transport is deliberately polling-first. The delta envelope is
transport-agnostic, so a future `/ws/chat` is additive.

## Translation

Integral, not bolted on. Every message stores a detected `source_language` and
confidence. `requestTranslations` returns cached rows only; a miss is enqueued on
`BaselineTranslationQueue` and the result arrives through `pollChats.translations`
(or `pollWildlands.translations`). The queue uses one long-lived worker and sends
one batched `/translate` request per drain. Translations are stored per
`(message_id, target_language, engine, model_version)` with a `tier`
(`baseline`/`premium`). A queued job carries the source message `version`; a result
that arrives after an edit is discarded. The UI shows the original and a
collapsible translation (shown by default).

The baseline engine is lazy per viewer. Monthly-pass authors fan out immediately
in Phase 2: one LLM call carries the conversation context and the languages of
active adults in the room (author, minors, and either-direction blocks excluded;
frequency-ordered and capped by `translation.json premium.max_target_languages`).
Cached premium rows are shared with every adult viewer reading that language.
`PremiumTranslationQueue` is the inert Phase 2 seam and is not started in Phase 1.

Test-only probe: `testTranslationTargets` is registered only when
`RAVENEST_TEST_TRANSLATION_TARGETS=1`. It returns
`{ languages: [...] }` for a `chat_id`/`source_language` pair and exists solely so
`tools/translation_smoke.sh` can assert the premium room-language rules.

Engines (`server/chat/TranslationEngine.hpp`):

- **Baseline** — `MadladTranslationEngine` calls the internal localhost sidecar
  (`server/translation/`): MADLAD-400-3B via CTranslate2, Lingua detection. If
  the sidecar is down the game degrades to the original text.
- **Premium LLM** — `StubLlmTranslationEngine`, deliberately inert. The seam
  accepts a target-language set and conversation context so a real backend is
  additive (deferred).

Per-character language preferences are stored in `chat_language_prefs` (absence
= enabled; default: translate every source language except the account's
**display language**). The display language is the interface language chosen at
first launch and persisted on `users.language` at account creation; the client
adopts it on every device. When no `lang` is supplied, the server defaults the
translation target to it.

## Notifications (Web Push)

`PushSender` implements VAPID (ES256 JWT) + RFC 8291 `aes128gcm` encryption and
POSTs via libcurl. Subscriptions are keyed on **account**; one logical push is
emitted per `(account, chat, message)` and fanned out to every account endpoint.
Eligibility is still per character: not wildlands; not chat-muted; author not
person-muted/blocked; DMs push for friends (per pref) or `notify_level='all'`;
group/barony/dukedom push for mentions when `group_mentions` is on, or for any
message when `notify_level='all'`. Eligibility is OR across the account: a muted
character does not veto another eligible character, and a mention never overrides
that character's mute. New memberships default to `notify_level='mentions'`;
existing rows keep their stored value. Chat settings exposes the per-chat
All/Mentions/None level. `all` explicitly overrides the global DM/group
preference for that chat. Delivery is asynchronous: the send handler only
enqueues an immutable event; a dedicated push dispatcher resolves recipients and
performs the network requests. Device opt-in markers live in IndexedDB; app load
silently re-registers an existing subscription for an account that already
enabled push on that device, and the service worker stores
`pushsubscriptionchange` rotations for the page to sync. Logout does not change
push state. The service worker (`client/public/sw.js`) suppresses the OS
notification when a client window is focused (per-device dedupe).

The encrypted payload is a JSON envelope (`title`, `body`, `summary`,
`more_suffix`, `icon`, `badge`, `chat_id`, `message_id`, `message_seq`,
`timestamp`, `preview_enabled`, `url`). Direct-chat titles use the sender's
viewer-relative name; group titles use the chat name; barony/dukedom titles use
the same viewer-relative projection as the chat list, so minors never receive the
custom honor name. The representative character is chosen per active
subscription/device as the lowest-id eligible character whose source language is
enabled, so title/body and translation are resolved per device.

`include_body` is per device and defaults on. When off for a device, that device's
payload body is the localized `push_body_hidden` text, `preview_enabled` is
false, and no message text is serialized or translated for it. The service worker
aggregates one notification per chat and deep-links to the exact message.

Separately, every `ravenest_staff.notifications` row may produce one
account-notification push. Per-device `notification_types` controls each kind;
`group_invite` and `friend_request` default off. Per-device account push is
eligible when at least one character has `push_enabled = 1` on that device, and
it ignores the chat-only `include_body` setting. Support replies/tickets use generic copy; player messages
to staff never create notifications or pushes. Group invites and friend requests
now create inbox notification kinds and route to `#/activity/chat`.

Push bodies are translated exactly as the representative recipient would see the
message when viewing it: to their display language (`users.language`), skipping
when the source matches the display language or the recipient disabled that
source language. Push performs a cached lookup only; a miss enqueues background
work and sends the original body. It never performs sidecar or LLM I/O inline.
The recipient still sees the translation when they open the chat.

Setup, key generation, multi-server consistency, and the deploy gate are in
`server/docs/web_push.md`. Server config/content deploys run
`tools/check_push_config.py --require-keys` and refuse a missing or invalid
`game/config/push.json` before any remote write. The chat-mute check is enforced
in `collect_chat_push_candidates` / `candidate_allowed_for_device_prefs` (not
only unread accounting), matching `api/setChatSettings.md`. Per-device/per-character push preferences are read
there and exposed through `getPushPreferences` / `setPushPreferences` in the
account settings panel; per-chat mute/notify level stays character-wide.

## Moderation, staff, and admin

Chat-level bans (`chat_bans`) and an append-only `moderation_log` retained
forever. `mods_see_blocked` (config, default true) lets moderators see blocked
users in chats they moderate.

Three separate authorization domains:

1. **Scoped chat moderation** — `chat_members.role` (`owner`/`moderator`), one
   chat.
2. **Chat-wide admin allowlist** — `game/config/chat_admins.json`, chat-only.
3. **Game staff** — `ravenest_staff` roles/capabilities. Staff with
   `chat.moderate_any` can view and moderate any chat server-side, independent
   of the client's opt-in moderation-mode toggle. Staff identity locks live in
   `server/docs/chat_identity_lock.md`.

Every scoped moderation action (ban/unban, kick, delete message, set/clear
moderator, rename group) and every staff-wide moderation action is written to
the shared append-only journal in `ravenest_staff`; staff with `staff.undo` can undo
it. The journal also records sensitive staff chat reads. See
`docs/staff_action_journal.md`.

`social_restricted` accounts cannot send chat messages, open DMs, send friend
requests, create/invite to groups, or join/create baronies; solo play remains
available.

## Rate limiting

Per account: `1/s`, `30/min`, `100/5min` (config). A breach records a violation
and applies the next escalating timeout
(`30s → 5m → 30m → 2h → 24h → 7d`); levels decay after `decay_seconds`.
Enforced on `sendChatMessage`.

## Presence

In-memory only (`server/chat/Presence.hpp`): `chatHeartbeat` marks online (60s
TTL); `setChatTyping` sets a ~5s typing flag. `getFriendPresence` returns
online/typing for friends. Nothing is persisted; a restart drops everyone
offline.

## Deferred seams

- Real LLM translation backend.
- Wildlands topics (`chats.topic_id` reserved).
- Admin-contact / appeal subsystem.
- Dukedom membership.
- GIF provider/curation (one server-provided GIF per message; `messages.gif`).
- Library-translation reaping.
- Server-side search (search is client-side over the loaded window).
- Asynchronous push dispatch (push fan-out runs on the HTTP worker pool; a dedicated push pool is a follow-up).
