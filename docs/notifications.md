# Notifications

Notifications are account-level, system-generated, and unobtrusive. They are
not a gameplay card and are not a place for staff-authored explanations — those
belong in support tickets.

## Storage

`ravenest_staff` `notifications`:

- `id`, `account_id`, optional `character_id`
- `kind`: `moderation_action`, `moderation_reversal`, `social_restriction`,
  `support_lock`, `support_reply`, `support_ticket`, `staff_notice`,
  `group_invite`, `friend_request`
- `text_id` + `text_args` (the client resolves localized text)
- optional `ticket_id`, `action_id`, `route`
- `created_at`, `read_at`

## Rules

- Persist until read; read notifications remain in the inbox.
- Mark one or all read.
- A restricted or support-locked account can still read notifications.
- Names are the character's safe display name. Notifications never contain
  custom avatar keys or ticket free-text bodies.
- Generated for: adult-status changes, social restrictions, support locks,
  name/avatar moderation, barony identity changes, chat bans/kicks, message
  deletion, support replies, staff-created tickets, support/unstick notices,
  reversal of a moderation action, group invitations, and friend requests.
- Reversal notifications link to the compensating journal entry and the support
  surface.
- Every inbox item may also produce one account Web Push per active device. The
  type registry controls the default; `group_invite` and `friend_request`
  default off. Support replies/tickets push generic copy and never include the
  ticket subject or body. Player messages to staff never create notifications or
  pushes.
- Push preferences are per device (account+device, plus character for chat
  eligibility). Account push is suppressed for a device when its kind is off or
  every character has notifications off on that device; it is not gated by the
  chat-only `include_body` preview setting. Inbox rows are unaffected by push
  preferences.

## Text ids

`ui_notification_*` files live in `game/text/en/`. The client substitutes
`{key}` tokens from `text_args`. Group invitations and friend requests use
`ui_notification_group_invite` and `ui_notification_friend_request`. Account push
titles use `push_notification_title_*`; support reply/ticket pushes use generic
`push_notification_support_*_body` text and never the ticket subject or body.
