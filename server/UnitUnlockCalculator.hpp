#pragma once
#include <nlohmann/json.hpp>
#include "db/postgres_sqlite_compat.hpp"
#include "GameConfigCache.hpp"
#include <string>

class UnitUnlockCalculator {
public:
    static void grant_starting_unlocks(const config_snapshot& config_cache, sqlite::database& db, int character_id, int64_t timestamp);

    static nlohmann::json get_player_unlocks(sqlite::database& db, int character_id);

    /**
     * Returns picker piece ids in introduction order: starting unlocks first,
     * then milestones sorted by required completed-level count (file order
     * breaks ties), each reward's units then towers. Used by the Tower Defense
     * picker columns so older pieces sit above newer ones.
     */
    static nlohmann::json get_piece_order(const config_snapshot& config_cache);

    static nlohmann::json check_and_grant_milestones(
        const config_snapshot& config_cache,
        sqlite::database& db,
        int character_id,
        int completed_count,
        int64_t timestamp
    );
};
