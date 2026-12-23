# Authentication and sessions

## Passwords

- **Argon2id** PHC strings (`server/auth/Argon2.cpp`), 64 MiB, 3 iterations, 1 lane.
- Unknown usernames run a dummy Argon2id verification so login timing does not reveal account existence.
- Hashing/verification runs on an HTTP worker; it never blocks the uWS loop.
- Legacy SHA-512 hashes are not accepted; there is no SQLite data migration.

## Tokens

```text
access token:   rvs_at_<base64url(32 random bytes)>    15 minutes, in memory
refresh token:  rvs_rt_<base64url(32 random bytes)>    long-lived, no rotation
session id:     UUID v4
```

- Access token hashes live in `auth::SessionManager` in memory.
- Refresh token hashes live in `ravenest_game.user_sessions.refresh_token_hash`.
- Only SHA-256 hashes are stored; full tokens are never logged.
- Access tokens are validated without a database call.

## Sessions

- Multiple sessions per account.
- At most **5 active sessions**; the oldest `last_used_at` session is revoked when the cap is reached.
- Refresh updates `last_used_at` and re-sets the cookie (sliding `Max-Age`).
- Refresh tokens do not rotate; revoke on password change, adult-status change, account lock, or logout-all.

## Cookie

```text
Set-Cookie: ravenest_refresh=<token>;
            HttpOnly;
            Secure;
            SameSite=Lax;
            Path=/api/auth;
            Max-Age=34560000
```

- Host-only on the API host; no `Domain`.
- `Secure` is disabled only when `RAVENEST_COOKIE_SECURE=0` (local HTTP development).
- Auth responses set `Cache-Control: no-store`.

## REST surface

```text
POST /api/login                 body: {auth:{username,password}}
POST /api/createAccount         public; creates account only; sets refresh cookie
POST /api/createCharacter       Bearer; creates the first/all character(s)
POST /api/auth/refresh          cookie only; returns user/characters + session.access_token
POST /api/auth/logout           cookie only; revokes the refresh session
POST /api/auth/logoutAll        Bearer; revokes every session
POST /api/auth/changePassword   Bearer; revokes all other sessions
GET  /api/auth/sessions         Bearer
POST /api/auth/revokeSession    Bearer
```

The server normalizes the documented `/api/auth/<action>` paths to the internal
`auth<Action>` endpoint names before routing. Keep the slash paths in clients:
the refresh cookie is scoped to `Path=/api/auth` (and is therefore also sent to
`/api/auth/logout`).

Login, account creation, and refresh return the access token in the response
envelope, never in `data`:

```json
{ "status": "ok", "data": { ... }, "session": { "access_token": "rvs_at_..." } }
```

Account creation returns `data.characters: []`. The authenticated client then
calls `/api/createCharacter` to choose the character's safe name and sex. An
account may have zero characters until that step completes.

Ordinary authenticated responses contain no `session` object.

Normal endpoints use:

```http
Authorization: Bearer rvs_at_...
```

The old body `auth:{username,token}` form is accepted for transitional clients. Passwords are never accepted on normal endpoints.

## Errors

```text
401 token_missing
401 token_expired
401 token_invalid
401 invalid_credentials
401 invalid_refresh_token
403 origin_not_allowed
429 rate_limited
503 server_busy
```

`401` responses include `WWW-Authenticate: Bearer`.

## Revocation triggers

- logout: one session
- logout-all / password change: all sessions (password change keeps the current one)
- adult-status change: all sessions (forces re-login)
- account lock/ban: all sessions
- session cap: least-recently-used
- character create: update `character_ids` in the in-memory account snapshots

## Client

- Access token exists only in JS memory.
- Refresh uses `fetch(..., {credentials:'include'})` against `/api/auth/refresh`.
- Transient refresh failures (network/5xx/429) retry with backoff; only a
  definitive `401 invalid_refresh_token` clears the local session and returns
  the player to login.
- `authenticatedPost` treats `HTTP 401` as an auth rejection even when the body
  is empty/non-JSON, refreshes once, and retries the original request.
- Every authenticated REST helper in `client/src/lib/api.ts` calls
  `authenticatedPost`; helpers do not take token snapshots or call `apiPost`
  directly. Only public/credential-in-body helpers (`login`, `createAccount`,
  `getRegistrationConfig`, `getTexts`, `getUITextures`) may use `apiPost`.
  This is enforced by `tools/check_authenticated_api.py` and covered by the
  mocked-fetch regression `tools/auth_transparent_retry_test.mjs` (both wired
  into `npm run check`).
- WebSocket combat auth (`CombatNetClient.send_auth`) and legacy
  `with_avatar_auth` query-token avatar URLs are not part of the REST refresh
  path; their token-refresh follow-up is tracked in `TODO.md` (AUTH-1).
- Token generation prevents a late 401 from starting a second refresh after
  another request already replaced the token; the late request retries with the
  current token.
- Transient refresh unavailability keeps the request pending behind the global
  reconnect overlay. Feature code never receives a refresh or auth-token error;
  non-auth transport failures are surfaced as typed retry/reconciliation errors.
- Mutating requests marked `retry_policy: 'idempotent'` carry a stable
  `request_id`; Tower Defense completion uses this so a replayed report cannot
  advance the wave twice.
- Refresh attempts and failures log to the browser console under `[auth]`:
  attempt number/URL, HTTP status, error code, retry delay, and terminal
  unavailability. Tokens and cookies are never logged.
- Startup restores the session by refreshing, not by replaying a stored password.
- Legacy OPFS password keys are deleted; no credential is written to disk.
- `with_avatar_auth` only appends query credentials for the legacy bare
  `/api/avatar/<id>` route. New local avatars use an unguessable
  `/api/avatar/<id>/<content-key>` capability URL; R2 avatars are capability
  URLs too.

## Diagnosing refresh failures

Use the installed host-side diagnostic:

```bash
RAVENEST_REFRESH_COOKIE='rvs_rt_...' ./tools/diagnose_auth.sh
./tools/diagnose_auth.sh --cookie-file /tmp/refresh.cookie
./tools/diagnose_auth.sh --dry-run
```

It calls `/api/auth/refresh`, prints the status and safe response fields, and
classifies the result as refresh success, invalid session, server/API failure,
or transport failure. It never prints the refresh token or access token.

Use the generic log fetcher for the related server logs:

```bash
./tools/fetch_logs.sh --since 30m \
  --grep 'authRefresh|refresh failed|could not load session|what='
```

The diagnostic sends the cookie through a temporary mode-600 curl config, not
through command-line arguments. Prefer `RAVENEST_REFRESH_COOKIE` or
`--cookie-file` over pasting tokens into a shell history.

Exit codes: `0` refresh works, `1` the session is invalid (sign in again), `2`
server/API failure, `3` usage/config/cookie problem.

The server logs refresh attempts under `[authRefresh]` with the client IP,
cookie/token presence, outcome, account/session ids, and duration. It never logs
the cookie or either token. Unrouted `auth/*` paths log a warning instead of
silently falling through to the generic `token_missing` response.

Regression tests:

```bash
bash tools/auth_refresh_smoke.sh [PORT]
node tools/auth_retry_test.mjs
node tools/auth_transparent_retry_test.mjs
python3 tools/check_authenticated_api.py
```

`auth_refresh_smoke.sh` exercises the server refresh/logout contract;
`auth_retry_test.mjs` asserts the client treats empty/non-JSON 401s, auth flags,
and token errors as refreshable while ordinary domain errors are not;
`auth_transparent_retry_test.mjs` verifies migrated helpers refresh once and
retry through a mocked fetch layer; `check_authenticated_api.py` rejects new
legacy token-snapshot helpers or direct `apiPost` calls.

## Deployment note

In-memory access tokens are per-process. Pre-alpha runs a single server process. Multi-process deployments need a shared token/session layer (e.g. Redis) or sticky sessions; this is out of scope for Phase 1.
