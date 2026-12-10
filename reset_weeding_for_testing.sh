#!/usr/bin/env bash
# Clears weeding (Assarter / Wildlands Marche) progress, sessions, and guided
# tours for all characters.
# Usage: ./reset_weeding_for_testing.sh [db_url]
# Alias: ./reset_assarter_for_testing.sh [db_url]
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
# shellcheck source=tools/_game_db_common.sh
. "$SCRIPT_DIR/tools/_game_db_common.sh"

DB_URL="$(resolve_game_db_url "${1:-}")" || exit 1
game_db_common_require_psql || exit 1

psql "$DB_URL" -v ON_ERROR_STOP=1 <<'SQL'
DELETE FROM mini_game_progress WHERE mini_game = 'weeding';
DELETE FROM weeding_sessions;
DELETE FROM character_tour_progress WHERE tour_id LIKE 'wd_%';
UPDATE player_game_state
SET current_mini_game = NULL, current_level_id = NULL
WHERE current_mini_game = 'weeding';
SQL
echo "Weeding progress cleared."
