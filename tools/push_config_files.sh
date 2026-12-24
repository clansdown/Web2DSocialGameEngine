#!/usr/bin/env bash
#
# push_config_files.sh — validate, mirror game/config/ to the API server, reload.
#
# Runs the config linter first and refuses to push when there are errors. Skips
# the client build, R2, and Pages. The server content scope is `config`, so only
# game/config/ is mirrored; the installed reload helper (SIGHUP) is invoked
# afterwards. Pass --no-reload to push files without reloading.

set -euo pipefail

TOOLS_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"

# Keep help usable even when the working tree has config errors.
for arg in "$@"; do
    case "$arg" in
        -h | --help)
            exec bash "$TOOLS_DIR/install.sh" \
                --skip-build --skip-r2 --skip-pages \
                --server-content config "$@"
            ;;
    esac
done

if ! python3 "$TOOLS_DIR/check_configs.py" --quiet; then
    printf 'error: config validation failed; refusing to push\n' >&2
    exit 1
fi

exec bash "$TOOLS_DIR/install.sh" \
    --skip-build --skip-r2 --skip-pages \
    --server-content config "$@"
