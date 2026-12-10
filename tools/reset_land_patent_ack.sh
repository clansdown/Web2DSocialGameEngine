#!/usr/bin/env bash
# Clears land_patent_acknowledged for a character so the patent screen reappears.
# Usage: ./tools/reset_land_patent_ack.sh <character_id> [db_url]
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
# shellcheck source=tools/_game_db_common.sh
. "$SCRIPT_DIR/_game_db_common.sh"

CHARACTER_ID="${1:-}"
DB_URL="$(resolve_game_db_url "${2:-}")" || exit 1
game_db_common_require_psql || exit 1

if [ -z "$CHARACTER_ID" ]; then
    psql "$DB_URL" -v ON_ERROR_STOP=1 -c \
        "SELECT id, display_name, COALESCE(archetype, '(none)') AS archetype
         FROM characters ORDER BY id;"
    echo "Usage: $0 <character_id> [db_url]"
    exit 0
fi

COUNT=$(psql "$DB_URL" -v ON_ERROR_STOP=1 -At \
    -c "SELECT COUNT(*) FROM characters WHERE id = $CHARACTER_ID;")
if [ "$COUNT" = "0" ]; then
    echo "Character $CHARACTER_ID not found"
    exit 1
fi

psql "$DB_URL" -v ON_ERROR_STOP=1 \
    -c "UPDATE player_game_state SET land_patent_acknowledged = 0 WHERE character_id = $CHARACTER_ID;"
echo "Cleared land_patent_acknowledged for character $CHARACTER_ID."
