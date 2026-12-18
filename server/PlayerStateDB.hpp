#pragma once
#include <nlohmann/json.hpp>
#include "db/postgres_sqlite_compat.hpp"
#include <string>
#include <vector>
#include <optional>
#include <cstdint>

struct MiniGameProgressRow {
    int id;
    int character_id;
    std::string mini_game;
    int level_id;
    bool completed;
    int best_score;
    int times_played;
    int64_t last_played;

    nlohmann::json toJson() const;
};

struct PlayerGameStateRow {
    int character_id;
    std::string game_phase;
    std::optional<std::string> current_mini_game;
    std::optional<int> current_level_id;
    bool base_unlocked;
    bool land_patent_acknowledged = false;
    bool manor_intro_seen = false;
    std::optional<std::string> honor_name;
    int64_t entered_at;
    int64_t last_updated;
    std::vector<MiniGameProgressRow> progress;
    std::vector<std::string> available_activities;

    nlohmann::json toJson() const;
};

struct GameSessionRow {
    int id;
    int character_id;
    std::string mini_game;
    int level_id;
    int64_t started_at;
    int64_t last_activity;
    int total_rounds;
    int current_round;
    int difficulty;
    int lives;
    int gold;
    int round_gold_limit = 1000;
    std::string state;
    std::string placements;
    std::string last_td_request_id;
    std::string last_td_response;
    std::string map_json;

    nlohmann::json toJson() const;
};

struct WeedingSessionRow {
    int id;
    int character_id;
    int level_id;
    int64_t started_at;
    int64_t last_activity;
    std::string state;
    nlohmann::json session_json;
    nlohmann::json toJson() const;
};

struct EndMiniGameResult {
    bool completed;
    bool first_completion = false;
    int new_times_played;
    int new_best_score;
    bool all_levels_done;
    bool base_unlocked;
};

namespace player_state_db {

PlayerGameStateRow get_player_game_state(sqlite::database& db, int character_id);

std::optional<std::string> get_character_archetype(sqlite::database& db, int character_id);

void create_player_game_state(sqlite::database& db, int character_id);

// Marks every active intro-campaign session for the character as abandoned
// without touching mini_game_progress. Returns the number of session rows
// affected across game_sessions and weeding_sessions.
int abandon_active_sessions(sqlite::database& db, int character_id, int64_t timestamp);

// Deletes every mini_game_progress row for one mini-game. Used only by the
// "abandon" intro-campaign switch mode.
int delete_mini_game_progress(sqlite::database& db, int character_id,
                              const std::string& mini_game);

void start_mini_game(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, int64_t timestamp);

EndMiniGameResult end_mini_game(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, bool won, int score, int64_t timestamp, int expected_total_levels = 9);

bool has_completed_previous_level(sqlite::database& db, int character_id, const std::string& mini_game, int level_id);

std::optional<int> get_next_incomplete_level(sqlite::database& db, int character_id, const std::string& mini_game, int total_levels);

void unlock_base(sqlite::database& db, int character_id, int64_t timestamp);

void clear_current_mini_game(sqlite::database& db, int character_id, int64_t timestamp);

void earn_land_patent(sqlite::database& db, int character_id, int64_t timestamp);

void acknowledge_land_patent(sqlite::database& db, int character_id);
void acknowledge_manor_intro(sqlite::database& db, int character_id);

void start_baron_track(sqlite::database& db, int character_id, int64_t timestamp, const std::optional<std::string>& honor_name);

void earn_baron_right(sqlite::database& db, int character_id, int64_t timestamp);

// A lone knight's manor, unattached to any barony. base_unlocked=1 (manor play)
// but no barony membership. `enter_freehold_qualified` is the same state after
// the mesne-lord requirements are met (the apply button appears).
void enter_freehold(sqlite::database& db, int character_id, int64_t timestamp);

void enter_freehold_qualified(sqlite::database& db, int character_id, int64_t timestamp);

// Records when the character last left a barony (drives the join cooldown).
void set_barony_left_at(sqlite::database& db, int character_id, int64_t timestamp);

// Game session management
GameSessionRow create_game_session(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, int difficulty, int total_rounds, int starting_gold, int round_gold_limit, int64_t timestamp);

std::optional<GameSessionRow> get_game_session(sqlite::database& db, int session_id);

std::optional<GameSessionRow> get_game_session_any(sqlite::database& db, int session_id);

std::optional<GameSessionRow> get_active_session(sqlite::database& db, int character_id, const std::string& mini_game);

    bool update_game_session(sqlite::database& db, int session_id, int lives, int gold, const std::string& state, int64_t timestamp, const std::string& placements = "");

    // Completion update that also records the idempotency id/response and,
    // when supplied, the next wave's spawn schedule.
    bool complete_game_session(sqlite::database& db, int session_id, int lives, int gold,
                               const std::string& state, int64_t timestamp,
                               const std::string& placements,
                               const std::string& request_id,
                               const std::string& response_json,
                               const std::string& spawn_schedule_json);

    void store_spawn_schedule(sqlite::database& db, int session_id, const nlohmann::json& schedule);

    void store_session_map(sqlite::database& db, int session_id, const nlohmann::json& map_metadata);

    nlohmann::json load_spawn_schedule(sqlite::database& db, int session_id);

    WeedingSessionRow create_weeding_session(sqlite::database& db, int character_id, int level_id, int64_t timestamp, const nlohmann::json& session_json);
    std::optional<WeedingSessionRow> get_weeding_session(sqlite::database& db, int session_id);
    std::optional<WeedingSessionRow> get_active_weeding_session(sqlite::database& db, int character_id);
    bool update_weeding_session(sqlite::database& db, int session_id, const nlohmann::json& session_json, const std::string& state, int64_t timestamp);

} // namespace player_state_db
