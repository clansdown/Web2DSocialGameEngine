# REST response contract

All REST endpoints return the same envelope:

```json
{
  "status": "ok",
  "data": { ... domain payload ... }
}
```

Errors use the same envelope with an `error` string (and optionally
`error_code`). `needs_auth` and `auth_failed` are auth-state flags.

## `data` is domain data only

`data` belongs to the endpoint. It must never contain session or authentication
metadata such as `token`, `access_token`, or `session`. This matters for
map-shaped responses: a mini-game config map must contain only mini-games, and a
building config map must contain only buildings.

## Access token issuance

The access token is returned only when a token is issued or rotated:

```json
{
  "status": "ok",
  "data": { ... },
  "session": {
    "access_token": "rvs_at_..."
  }
}
```

This applies to:

- `POST /api/login`
- `POST /api/createAccount`
- `POST /api/auth/refresh`

Ordinary authenticated requests do not echo or rotate the access token, so they
have no `session` field. Future token rotation must attach `session` centrally
from the auth layer; handlers must not write token fields into `data`.

## Refresh token

The refresh token is transport-only. It is sent as an HttpOnly cookie:

```text
Set-Cookie: ravenest_refresh=rvs_rt_...;
            HttpOnly; Secure; SameSite=Lax; Path=/api/auth; Max-Age=34560000
```

It is never serialized into JSON.

## Caching

Any response carrying `session` is sent with:

```text
Cache-Control: no-store
Pragma: no-cache
```

## Compatibility

This is a hard-cutover contract. Client builds that still read `data.token` are
not compatible with a server that implements this contract. Deploy the client
and server together.

## Guards

- Runtime: `bash tools/api_contract_smoke.sh [PORT]`
- Static: `python3 tools/check_api_contract.py`
