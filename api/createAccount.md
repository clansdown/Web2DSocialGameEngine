# POST /api/createAccount

Create a new user account and automatically log in. This endpoint does **not**
create a character; the authenticated client calls `/api/createCharacter` next.

> Account creation always starts **non-adult**. The character name, sex, and
> portrait are chosen on the following character-creation screen. Custom names,
> custom portraits, and 18+ status are post-creation Profile/character actions.
> See `docs/adult_verification.md` for verification details.

## Request

```json
{
  "username": "new_player",
  "password": "password_value",
  "language": "en",
  "invitation_code": "ABCD-EFGH-JKLM"
}
```

| Field | Type | Required | Description |
|---|---|---|---|
| username | string | Yes | Login username (case-insensitively unique) |
| password | string | Yes | Account password (minimum 8 characters, client-enforced) |
| language | string | No | Chosen interface / display language (default `"en"`); also the default chat translation target |
| invitation_code | string | Conditional | Required when the server is in `global_code` or `invite_only` registration mode. Ignored in `off` mode. Dashes/spaces are optional. |

No authentication is required.

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "user_id": 1,
    "username": "new_player",
    "adult": false,
    "language": "en",
    "characters": []
  },
  "session": {
    "access_token": "rvs_at_..."
  }
}
```

| Field | Type | Description |
|---|---|---|
| user_id | integer | New account id |
| username | string | Created username |
| adult | boolean | Always `false` at creation |
| language | string | Persisted interface / display language |
| characters | array | Always empty; call `/api/createCharacter` next |
| session.access_token | string | Access token for immediate authenticated requests |

### Errors

```json
{
  "status": "ok",
  "data": {},
  "error": "username and password required"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "Username already exists"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "invalid_invitation_code"
}
```

```json
{
  "status": "ok",
  "data": { "retry_after_seconds": 600 },
  "error": "rate_limited"
}
```

## Implementation Notes

- Passwords are hashed with Argon2id.
- The account is created non-adult; `adult` in the response is always `false`.
- No character is created. Call `/api/createCharacter` with the new session token
  to choose the safe name and sex. The safe name is allocated there, with a
  unique suffix when the combination is taken (for example `CloudDragon-2`).
- A custom display name is set later via `/api/updateCharacterProfile`
  (`display_name` / `clear_display_name`), and 18+ status can be requested from
  the character-creation page or Profile activity.
- The response token is generated immediately and can be used for authenticated
  requests.
- The account-creation rate limiter is config-driven and in-memory. It applies
  in every registration mode, including `off`.

## Implementation Status

- Implemented
