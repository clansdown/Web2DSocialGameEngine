#!/bin/bash
# Print the open items from the repository TODO.md backlog.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TODO_FILE="$SCRIPT_DIR/../TODO.md"

if [ ! -f "$TODO_FILE" ]; then
    echo "TODO: no TODO.md found"
    exit 0
fi

open_count="$(grep -c '^- \[ \]' "$TODO_FILE" || true)"
if [ "$open_count" -eq 0 ]; then
    echo "TODO: 0 open items"
    exit 0
fi

echo "TODO: $open_count open item(s)"
grep '^- \[ \]' "$TODO_FILE" | sed 's/^- \[ \] /  - /'
