#!/usr/bin/env bash
# Shared game-database URL resolution for local reset/test scripts.
#
# Resolution order:
#   1. explicit URL argument
#   2. RAVENEST_GAME_DB_URL from the caller environment
#   3. the local dev env file written by tools/dev_postgres.sh
#      (default dev_run/dev_postgres.env; override with
#      RAVENEST_DEV_DB_ENV_FILE)
#
# The helper never starts PostgreSQL. It writes provenance to stderr and only
# the URL to stdout, so callers can use command substitution safely.

GAME_DB_COMMON_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"

# Prints the local dev env file path, honoring the dev_postgres.sh override.
game_db_common_dev_env_file() {
    printf '%s\n' "${RAVENEST_DEV_DB_ENV_FILE:-$GAME_DB_COMMON_ROOT/dev_run/dev_postgres.env}"
}

# Prints an actionable error when no database URL can be resolved.
game_db_common_missing_url_error() {
    local env_file="${1:-$(game_db_common_dev_env_file)}"
    printf 'Error: no game database URL is available.\n' >&2
    printf 'Pass a PostgreSQL URL, export RAVENEST_GAME_DB_URL, or start the local dev database:\n' >&2
    printf '  bash tools/dev_postgres.sh up\n' >&2
    printf 'The local dev database writes %s; this script reads it automatically.\n' "$env_file" >&2
}

# Requires the host psql client.
game_db_common_require_psql() {
    if command -v psql >/dev/null 2>&1; then
        return 0
    fi
    printf 'Error: psql is required (install postgresql-client).\n' >&2
    return 1
}

# Resolves the game database URL.
#
# @param $1 - Optional explicit PostgreSQL URL
# @returns 0 and prints the URL on stdout when resolved
# @returns 1 and prints an actionable error on stderr when unresolvable
resolve_game_db_url() {
    local explicit_url="${1:-}"
    if [ -n "$explicit_url" ]; then
        printf '[db] using explicit PostgreSQL URL\n' >&2
        printf '%s\n' "$explicit_url"
        return 0
    fi

    if [ -n "${RAVENEST_GAME_DB_URL:-}" ]; then
        printf '[db] using RAVENEST_GAME_DB_URL\n' >&2
        printf '%s\n' "$RAVENEST_GAME_DB_URL"
        return 0
    fi

    local env_file env_url
    env_file="$(game_db_common_dev_env_file)"
    if [ -f "$env_file" ]; then
        env_url="$(
            set +u
            # Keep any accidental output from the env file out of the URL.
            # shellcheck disable=SC1090
            . "$env_file" >&2
            printf '%s' "${RAVENEST_GAME_DB_URL:-}"
        )" || {
            printf 'Error: failed to read %s.\n' "$env_file" >&2
            return 1
        }
        if [ -n "$env_url" ]; then
            printf '[db] using RAVENEST_GAME_DB_URL from %s\n' "$env_file" >&2
            printf '%s\n' "$env_url"
            return 0
        fi
    fi

    game_db_common_missing_url_error "$env_file"
    return 1
}
