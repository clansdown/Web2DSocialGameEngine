#!/usr/bin/env bash
# Set a character's march progress (tower_defense wolf marche / weeding
# wildlands marche) to an exact point for testing campaign/phase flows.
#
# Progress lives in the PostgreSQL `mini_game_progress` table: one row per
# (character_id, mini_game, level_id). The track is determined by the
# character's current game_phase in player_game_state:
#   - initial_mission  -> starting track, levels 1-9
#   - baron_track      -> baron track, levels 10-25
#
# Usage:
#   ./tools/set_march_progress.sh                          # list characters
#   ./tools/set_march_progress.sh <target> <mini_game> <next_level> [db_url]
#   ./tools/set_march_progress.sh --reset-tours <target> <mini_game> <next_level> [db_url]
#
# <target>     numeric character id, username (exact), or display/safe name (substring).
# <mini_game>  tower_defense|wolf_marche|wolf|td  OR  weeding|wildlands_marche|assarter|wd
# <next_level> the next level the player will play, relative to the current marche.
# --reset-tours  also delete this character's guided-tour progress for the
#                matching level (tower_defense -> td_first_steps; weeding
#                levels 1-9 -> the level's wd_* tour).
#
# The database URL defaults to RAVENEST_GAME_DB_URL, then the local dev env
# file written by tools/dev_postgres.sh.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
# shellcheck source=tools/_game_db_common.sh
. "$SCRIPT_DIR/_game_db_common.sh"

RESET_TOURS=0
POSITIONAL=()
for arg in "$@"; do
    case "$arg" in
        --reset-tours) RESET_TOURS=1 ;;
        -*) echo "Error: unknown option '$arg'" >&2; exit 1 ;;
        *) POSITIONAL+=("$arg") ;;
    esac
done
if [ "${#POSITIONAL[@]}" -gt 0 ]; then
    set -- "${POSITIONAL[@]}"
else
    set --
fi

TARGET="${1:-}"
MINI_GAME_ARG="${2:-}"
NEXT_LEVEL_ARG="${3:-}"

if [ "$RESET_TOURS" -eq 1 ] &&
   { [ -z "$TARGET" ] || [ -z "$MINI_GAME_ARG" ] || [ -z "$NEXT_LEVEL_ARG" ]; }; then
    echo "Error: --reset-tours requires <target> <mini_game> <next_level>" >&2
    exit 1
fi

DB_URL="$(resolve_game_db_url "${4:-}")" || exit 1
game_db_common_require_psql || exit 1

case "$MINI_GAME_ARG" in
    tower_defense|wolf|wolf_marche|td) MINI_GAME="tower_defense" ;;
    weeding|wildlands|wildlands_marche|assarter|wd) MINI_GAME="weeding" ;;
    "") MINI_GAME="" ;;
    *) echo "Error: unknown mini_game '$MINI_GAME_ARG'"
       echo "Use tower_defense|wolf_marche|wolf|td  or  weeding|wildlands_marche|assarter|wd"
       exit 1 ;;
esac

psql_scalar() {
    psql "$DB_URL" -v ON_ERROR_STOP=1 -At -c "$1"
}

psql_table() {
    psql "$DB_URL" -v ON_ERROR_STOP=1 -c "$1"
}

LIST_SELECT="SELECT c.id AS id, c.display_name,
       COALESCE(u.username, '(no-user)') AS username,
       COALESCE(c.archetype, '(none)') AS archetype,
       COALESCE(p.game_phase, '(none)') AS game_phase
FROM characters c
LEFT JOIN users u ON u.id = c.user_id
LEFT JOIN player_game_state p ON p.character_id = c.id"

if [ -z "$TARGET" ]; then
    echo "Characters:"
    psql_table "$LIST_SELECT ORDER BY c.id;"
    echo ""
    echo "Usage: $0 <target> <mini_game> <next_level> [db_url]"
    exit 0
fi

if [ -z "$MINI_GAME" ]; then
    echo "Error: mini_game required" >&2
    exit 1
fi
if [ -z "$NEXT_LEVEL_ARG" ]; then
    echo "Error: next_level required" >&2
    exit 1
fi
if ! [[ "$NEXT_LEVEL_ARG" =~ ^[0-9]+$ ]]; then
    echo "Error: next_level must be an integer, got '$NEXT_LEVEL_ARG'" >&2
    exit 1
fi
NEXT_LEVEL=$((10#$NEXT_LEVEL_ARG))

if [[ "$TARGET" =~ ^[0-9]+$ ]]; then
    COUNT=$(psql_scalar "SELECT COUNT(*) FROM characters WHERE id = $TARGET;")
    if [ "$COUNT" = "0" ]; then
        echo "Character $TARGET not found"
        exit 1
    fi
    CHARACTER_ID="$TARGET"
else
    MATCH_ID=$(psql "$DB_URL" -v ON_ERROR_STOP=1 -At -v target="$TARGET" \
        -c "SELECT c.id FROM characters c JOIN users u ON u.id = c.user_id
            WHERE lower(u.username) = lower(:'target') ORDER BY c.id LIMIT 2;")
    MATCH_COUNT=$(printf '%s\n' "$MATCH_ID" | grep -c '^[0-9]' || true)

    if [ "$MATCH_COUNT" = "1" ]; then
        CHARACTER_ID="$MATCH_ID"
    elif [ "$MATCH_COUNT" -gt "1" ]; then
        echo "Username '$TARGET' matches multiple characters:"
        psql "$DB_URL" -v ON_ERROR_STOP=1 -v target="$TARGET" -c \
            "$LIST_SELECT WHERE lower(u.username) = lower(:'target') ORDER BY c.id;"
        exit 1
    else
        NAME_MATCH=$(psql "$DB_URL" -v ON_ERROR_STOP=1 -At -v target="$TARGET" \
            -c "SELECT c.id FROM characters c
                WHERE c.display_name ILIKE '%' || :'target' || '%'
                   OR c.safe_display_name ILIKE '%' || :'target' || '%'
                ORDER BY c.id;")
        NAME_COUNT=$(printf '%s\n' "$NAME_MATCH" | grep -c '^[0-9]' || true)

        if [ "$NAME_COUNT" = "0" ]; then
            echo "No character matches '$TARGET'."
            psql_table "$LIST_SELECT ORDER BY c.id;"
            exit 1
        elif [ "$NAME_COUNT" -gt "1" ]; then
            echo "'$TARGET' matches multiple characters:"
            psql "$DB_URL" -v ON_ERROR_STOP=1 -v target="$TARGET" -c \
                "$LIST_SELECT WHERE c.display_name ILIKE '%' || :'target' || '%'
                 OR c.safe_display_name ILIKE '%' || :'target' || '%' ORDER BY c.id;"
            exit 1
        fi
        CHARACTER_ID="$NAME_MATCH"
    fi
fi

PHASE=$(psql_scalar "SELECT game_phase FROM player_game_state WHERE character_id = $CHARACTER_ID;")
if [ -z "$PHASE" ]; then
    echo "Error: character $CHARACTER_ID has no player_game_state row" >&2
    exit 1
fi

case "$PHASE" in
    initial_mission) MAX_NEXT=10 ;;
    baron_track) MAX_NEXT=17 ;;
    *)
        echo "Error: character $CHARACTER_ID is in phase '$PHASE' — marches are not active." >&2
        exit 1
        ;;
esac

if [ "$NEXT_LEVEL" -lt 1 ] || [ "$NEXT_LEVEL" -gt "$MAX_NEXT" ]; then
    echo "Error: next_level $NEXT_LEVEL is out of range for phase '$PHASE' (1..$MAX_NEXT)." >&2
    exit 1
fi

# Keep these tour IDs in sync with game/config/tours.json. The weeding map is
# per level because each Wildlands level has its own onboarding tour.
TOUR_IDS_SQL=""
TOUR_LABEL=""
case "$MINI_GAME" in
    tower_defense)
        TOUR_IDS_SQL="'td_first_steps'"
        TOUR_LABEL="td_first_steps"
        ;;
    weeding)
        if [ "$PHASE" = "initial_mission" ] &&
           [ "$NEXT_LEVEL" -ge 1 ] && [ "$NEXT_LEVEL" -le 9 ]; then
            case "$NEXT_LEVEL" in
                1) TOUR_LABEL="wd_first_furrow" ;;
                2) TOUR_LABEL="wd_two_tools" ;;
                3) TOUR_LABEL="wd_billhook" ;;
                4) TOUR_LABEL="wd_seed_bag" ;;
                5) TOUR_LABEL="wd_brambles" ;;
                6) TOUR_LABEL="wd_axe" ;;
                7) TOUR_LABEL="wd_mattock" ;;
                8) TOUR_LABEL="wd_briar_root" ;;
                9) TOUR_LABEL="wd_sunn_hemp" ;;
            esac
            TOUR_IDS_SQL="'$TOUR_LABEL'"
        fi
        ;;
esac

DISPLAY_NAME=$(psql_scalar "SELECT display_name FROM characters WHERE id = $CHARACTER_ID;")
FILL_MAX=$((NEXT_LEVEL - 1))
TRACK_LABEL="regular marche"
if [ "$PHASE" = "baron_track" ]; then
    FILL_MAX=$((NEXT_LEVEL + 8))
    TRACK_LABEL="barony marche"
fi

echo "Setting $MINI_GAME march progress for character $CHARACTER_ID ($DISPLAY_NAME, phase: $PHASE)..."
echo "  Next $TRACK_LABEL level to play: $NEXT_LEVEL"
if [ "$PHASE" = "baron_track" ]; then
    echo "  Regular marche levels 1-9 also marked completed"
fi
if [ "$RESET_TOURS" -eq 1 ]; then
    if [ -n "$TOUR_IDS_SQL" ]; then
        echo "  Guided-tour progress will be reset: $TOUR_LABEL"
    else
        echo "  No guided tour is mapped for $MINI_GAME at this phase/level; guided-tour progress unchanged"
    fi
fi

NOW=$(date +%s)
{
    echo "BEGIN;"
    echo "DELETE FROM mini_game_progress WHERE character_id = $CHARACTER_ID AND mini_game = '$MINI_GAME';"
    if [ "$RESET_TOURS" -eq 1 ] && [ -n "$TOUR_IDS_SQL" ]; then
        echo "DELETE FROM character_tour_progress WHERE character_id = $CHARACTER_ID AND tour_id IN ($TOUR_IDS_SQL);"
    fi
    for ((i = 1; i <= FILL_MAX; i++)); do
        echo "INSERT INTO mini_game_progress (character_id, mini_game, level_id, completed, best_score, times_played, last_played) VALUES ($CHARACTER_ID, '$MINI_GAME', $i, 1, 0, 1, $NOW) ON CONFLICT (character_id, mini_game, level_id) DO UPDATE SET completed = 1, times_played = 1, last_played = $NOW;"
    done
    echo "COMMIT;"
} | psql "$DB_URL" -v ON_ERROR_STOP=1 >/dev/null

echo ""
echo "Resulting progress for $MINI_GAME:"
psql_table "SELECT level_id, completed, best_score, times_played
            FROM mini_game_progress
            WHERE character_id = $CHARACTER_ID AND mini_game = '$MINI_GAME'
            ORDER BY level_id;"
if [ "$RESET_TOURS" -eq 1 ] && [ -n "$TOUR_IDS_SQL" ]; then
    echo ""
    echo "Resulting guided-tour progress for $TOUR_LABEL:"
    psql_table "SELECT tour_id, tour_version, status, last_step_index, first_seen_at, updated_at
                FROM character_tour_progress
                WHERE character_id = $CHARACTER_ID AND tour_id IN ($TOUR_IDS_SQL)
                ORDER BY tour_id;"
fi
echo ""
echo "Game phase: $PHASE"
echo "Done."
