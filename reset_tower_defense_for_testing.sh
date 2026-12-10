#!/usr/bin/env bash
# Clears tower-defense progress, sessions, unlocks, and guided tour for all characters.
# Usage: ./reset_tower_defense_for_testing.sh [db_url]
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
# shellcheck source=tools/_game_db_common.sh
. "$SCRIPT_DIR/tools/_game_db_common.sh"

DB_URL="$(resolve_game_db_url "${1:-}")" || exit 1
game_db_common_require_psql || exit 1

psql "$DB_URL" -v ON_ERROR_STOP=1 <<'SQL'
DELETE FROM mini_game_progress WHERE mini_game = 'tower_defense';
DELETE FROM game_sessions WHERE mini_game = 'tower_defense';
DELETE FROM td_player_unlocks;
DELETE FROM character_tour_progress WHERE tour_id = 'td_first_steps';
SQL
echo "Tower-defense progress cleared."
