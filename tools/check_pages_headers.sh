#!/usr/bin/env bash
# Verify the Pages build always ships an always-revalidate service worker,
# manifest, and HTML. Exits non-zero when the _headers contract is missing or
# malformed.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HEADERS="${1:-$ROOT/client/public/_headers}"

fail() {
    echo "PAGES HEADERS FAILED: $*" >&2
    exit 1
}

[ -f "$HEADERS" ] || fail "missing $HEADERS"

require_no_cache() {
    local path="$1"
    awk -v target="$path" '
        BEGIN { in_block = 0; found = 0 }
        /^[^[:space:]]/ {
            in_block = ($0 == target)
            next
        }
        in_block && /^[[:space:]]+Cache-Control:[[:space:]]*no-cache[[:space:]]*$/ {
            found = 1
        }
        END { exit found ? 0 : 1 }
    ' "$HEADERS" || fail "$path is missing Cache-Control: no-cache"
}

require_no_cache "/sw.js"
require_no_cache "/manifest.webmanifest"
require_no_cache "/index.html"
require_no_cache "/"

echo "Pages headers: PASS ($HEADERS)"
