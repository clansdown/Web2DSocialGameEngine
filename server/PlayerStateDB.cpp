#include "PlayerStateDB.hpp"
#include "JsonHelpers.hpp"
#include <iostream>
#include <chrono>

nlohmann::json MiniGameProgressRow::toJson() const {
    nlohmann::json j;
    j["id"] = id;
    j["character_id"] = character_id;
    j["mini_game"] = mini_game;
    j["level_id"] = level_id;
    j["completed"] = completed;
    j["best_score"] = best_score;
    j["times_played"] = times_played;
    j["last_played"] = last_played;
    return j;
}

nlohmann::json GameSessionRow::toJson() const {
    nlohmann::json j;
    j["id"] = id;
    j["character_id"] = character_id;
    j["mini_game"] = mini_game;
    j["level_id"] = level_id;
    j["started_at"] = started_at;
    j["last_activity"] = last_activity;
    j["total_rounds"] = total_rounds;
    j["current_round"] = current_round;
    j["difficulty"] = difficulty;
    j["lives"] = lives;
    j["gold"] = gold;
    j["round_gold_limit"] = round_gold_limit;
    j["state"] = state;
    j["placements"] = placements;
    j["last_td_request_id"] = last_td_request_id;
    j["last_td_response"] = last_td_response;
    j["map_json"] = map_json;
    return j;
}

nlohmann::json WeedingSessionRow::toJson() const {
    nlohmann::json j;
    j["id"] = id;
    j["character_id"] = character_id;
    j["level_id"] = level_id;
    j["started_at"] = started_at;
    j["last_activity"] = last_activity;
    j["state"] = state;
    j["session_json"] = session_json;
    return j;
}

nlohmann::json PlayerGameStateRow::toJson() const {
    nlohmann::json j;
    j["character_id"] = character_id;
    j["game_phase"] = game_phase;
    j["current_mini_game"] = current_mini_game ? nlohmann::json(*current_mini_game) : nlohmann::json(nullptr);
    j["current_level_id"] = current_level_id ? nlohmann::json(*current_level_id) : nlohmann::json(nullptr);
    j["base_unlocked"] = base_unlocked;
    j["land_patent_acknowledged"] = land_patent_acknowledged;
    j["manor_intro_seen"] = manor_intro_seen;
    j["honor_name"] = honor_name ? nlohmann::json(*honor_name) : nlohmann::json(nullptr);
    j["entered_at"] = entered_at;
    j["last_updated"] = last_updated;

    nlohmann::json progress_arr = nlohmann::json::array();
    for (const auto& p : progress) {
        progress_arr.push_back(p.toJson());
    }
    j["progress"] = progress_arr;

    nlohmann::json activities_arr = nlohmann::json::array();
    for (const auto& a : available_activities) {
        activities_arr.push_back(a);
    }
    j["available_activities"] = activities_arr;

    return j;
}

namespace player_state_db {

PlayerGameStateRow get_player_game_state(sqlite::database& db, int character_id) {
    PlayerGameStateRow state;
    state.character_id = character_id;

    db << "SELECT game_phase, current_mini_game, current_level_id, base_unlocked, land_patent_acknowledged, manor_intro_seen, honor_name, entered_at, last_updated "
          "FROM player_game_state WHERE character_id = ?;"
       << character_id
       >> [&](std::string game_phase,
               std::optional<std::string> current_mini_game,
               std::optional<int> current_level_id,
               int base_unlocked,
               int land_patent_acknowledged,
               int manor_intro_seen,
               std::optional<std::string> honor_name,
               int64_t entered_at,
               int64_t last_updated) {
            state.game_phase = game_phase;
            state.current_mini_game = current_mini_game;
            state.current_level_id = current_level_id;
            state.base_unlocked = (base_unlocked != 0);
            state.land_patent_acknowledged = (land_patent_acknowledged != 0);
            state.manor_intro_seen = (manor_intro_seen != 0);
            state.honor_name = honor_name;
            state.entered_at = entered_at;
            state.last_updated = last_updated;
       };

    db << "SELECT id, character_id, mini_game, level_id, completed, best_score, times_played, last_played "
          "FROM mini_game_progress WHERE character_id = ? "
          "ORDER BY mini_game, level_id;"
       << character_id
       >> [&](int id, int cid, std::string mini_game, int level_id, int completed, int best_score, int times_played, int64_t last_played) {
            MiniGameProgressRow row;
            row.id = id;
            row.character_id = cid;
            row.mini_game = mini_game;
            row.level_id = level_id;
            row.completed = (completed != 0);
            row.best_score = best_score;
            row.times_played = times_played;
            row.last_played = last_played;
            state.progress.push_back(std::move(row));
       };

    return state;
}

std::optional<std::string> get_character_archetype(sqlite::database& db, int character_id) {
    std::optional<std::string> archetype;
    db << "SELECT archetype FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::optional<std::string> value) { archetype = std::move(value); };
    return archetype;
}

int abandon_active_sessions(sqlite::database& db, int character_id, int64_t timestamp) {
    int game_count = 0;
    db << "SELECT COUNT(*) FROM game_sessions "
          "WHERE character_id = ? AND state = 'active';"
       << character_id >> [&](int count) { game_count = count; };

    int weeding_count = 0;
    db << "SELECT COUNT(*) FROM weeding_sessions "
          "WHERE character_id = ? AND state = 'active';"
       << character_id >> [&](int count) { weeding_count = count; };

    if (game_count > 0) {
        db << "UPDATE game_sessions SET state = 'abandoned', last_activity = ? "
              "WHERE character_id = ? AND state = 'active';"
           << timestamp << character_id;
    }
    if (weeding_count > 0) {
        db << "UPDATE weeding_sessions SET state = 'abandoned', last_activity = ? "
              "WHERE character_id = ? AND state = 'active';"
           << timestamp << character_id;
    }
    return game_count + weeding_count;
}

int delete_mini_game_progress(sqlite::database& db, int character_id,
                              const std::string& mini_game) {
    if (mini_game.empty()) return 0;
    int count = 0;
    db << "SELECT COUNT(*) FROM mini_game_progress "
          "WHERE character_id = ? AND mini_game = ?;"
       << character_id << mini_game >> [&](int value) { count = value; };
    if (count > 0) {
        db << "DELETE FROM mini_game_progress "
              "WHERE character_id = ? AND mini_game = ?;"
           << character_id << mini_game;
    }
    return count;
}

void create_player_game_state(sqlite::database& db, int character_id) {
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    db << "INSERT OR IGNORE INTO player_game_state (character_id, game_phase, base_unlocked, entered_at, last_updated) "
          "VALUES (?, 'initial_mission', 0, ?, ?);"
       << character_id << now << now;
}

void start_mini_game(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "current_mini_game = ?, current_level_id = ?, entered_at = ?, last_updated = ? "
          "WHERE character_id = ?;"
       << mini_game << level_id << timestamp << timestamp << character_id;
}

EndMiniGameResult end_mini_game(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, bool won, int score, int64_t timestamp, int expected_total_levels) {
    EndMiniGameResult result;
    result.completed = won;
    result.all_levels_done = false;
    result.base_unlocked = false;

    if (won) {
        int existing_id = 0;
        int existing_completed = 0;
        int existing_best = 0;
        int existing_times = 0;

        db << "SELECT id, completed, best_score, times_played FROM mini_game_progress "
              "WHERE character_id = ? AND mini_game = ? AND level_id = ?;"
           << character_id << mini_game << level_id
           >> [&](int id, int completed, int best_score, int times_played) {
                existing_id = id;
                existing_completed = completed;
                existing_best = best_score;
                existing_times = times_played;
            };

        result.first_completion = (existing_completed == 0);

        if (existing_id == 0) {
            db << "INSERT INTO mini_game_progress (character_id, mini_game, level_id, completed, best_score, times_played, last_played) "
                  "VALUES (?, ?, ?, 1, ?, 1, ?);"
               << character_id << mini_game << level_id << score << timestamp;

            result.new_times_played = 1;
            result.new_best_score = score;
        } else {
            int new_times = existing_times + 1;
            int new_best = std::max(existing_best, score);

            db << "UPDATE mini_game_progress SET completed = 1, best_score = ?, times_played = ?, last_played = ? "
                  "WHERE id = ?;"
               << new_best << new_times << timestamp << existing_id;

            result.new_times_played = new_times;
            result.new_best_score = new_best;
        }

        int total_levels = 0;
        int completed_levels = 0;

        db << "SELECT COUNT(*), SUM(completed) FROM mini_game_progress "
              "WHERE character_id = ? AND mini_game = ?;"
           << character_id << mini_game
           >> [&](int total, std::optional<int> completed_sum) {
                total_levels = total;
                completed_levels = completed_sum.value_or(0);
            };

        if (total_levels >= expected_total_levels && completed_levels >= expected_total_levels) {
            result.all_levels_done = true;
        }
    } else {
        int existing_times = 0;
        db << "SELECT times_played FROM mini_game_progress "
              "WHERE character_id = ? AND mini_game = ? AND level_id = ?;"
           << character_id << mini_game << level_id
           >> [&](int times_played) {
                existing_times = times_played;
            };

        if (existing_times == 0) {
            db << "INSERT INTO mini_game_progress (character_id, mini_game, level_id, completed, best_score, times_played, last_played) "
                  "VALUES (?, ?, ?, 0, 0, 1, ?);"
               << character_id << mini_game << level_id << timestamp;
            result.new_times_played = 1;
        } else {
            int new_times = existing_times + 1;
            db << "UPDATE mini_game_progress SET times_played = ?, last_played = ? "
                  "WHERE character_id = ? AND mini_game = ? AND level_id = ?;"
               << new_times << timestamp << character_id << mini_game << level_id;
            result.new_times_played = new_times;
        }
        result.new_best_score = 0;
    }

    return result;
}

bool has_completed_previous_level(sqlite::database& db, int character_id, const std::string& mini_game, int level_id) {
    if (level_id <= 1) {
        return true;
    }

    int completed = 0;
    db << "SELECT COALESCE(completed, 0) FROM mini_game_progress "
          "WHERE character_id = ? AND mini_game = ? AND level_id = ?;"
       << character_id << mini_game << (level_id - 1)
       >> [&](int c) { completed = c; };

    return completed != 0;
}

std::optional<int> get_next_incomplete_level(sqlite::database& db, int character_id, const std::string& mini_game, int total_levels) {
    for (int id = 1; id <= total_levels; ++id) {
        int completed = 0;
        db << "SELECT COALESCE(completed, 0) FROM mini_game_progress "
              "WHERE character_id = ? AND mini_game = ? AND level_id = ?;"
           << character_id << mini_game << id
           >> [&](int c) { completed = c; };

        if (completed == 0) {
            return id;
        }
    }

    return std::nullopt;
}

void unlock_base(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "game_phase = 'sandbox', base_unlocked = 1, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void clear_current_mini_game(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "current_mini_game = NULL, current_level_id = NULL, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void earn_land_patent(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "game_phase = 'land_patent', land_patent_acknowledged = 0, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void acknowledge_land_patent(sqlite::database& db, int character_id) {
    db << "UPDATE player_game_state SET land_patent_acknowledged = 1 WHERE character_id = ?;"
       << character_id;
}

void acknowledge_manor_intro(sqlite::database& db, int character_id) {
    db << "UPDATE player_game_state SET manor_intro_seen = 1 WHERE character_id = ?;"
       << character_id;
}

void start_baron_track(sqlite::database& db, int character_id, int64_t timestamp, const std::optional<std::string>& honor_name) {
    if (honor_name && !honor_name->empty()) {
        db << "UPDATE player_game_state SET "
              "game_phase = 'baron_track', honor_name = ?, last_updated = ? "
              "WHERE character_id = ?;"
           << *honor_name << timestamp << character_id;
    } else {
        db << "UPDATE player_game_state SET "
              "game_phase = 'baron_track', last_updated = ? "
              "WHERE character_id = ?;"
           << timestamp << character_id;
    }
}

void earn_baron_right(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "game_phase = 'baron_right', last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void enter_freehold(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "game_phase = 'freehold', base_unlocked = 1, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void enter_freehold_qualified(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET "
          "game_phase = 'freehold_qualified', base_unlocked = 1, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << character_id;
}

void set_barony_left_at(sqlite::database& db, int character_id, int64_t timestamp) {
    db << "UPDATE player_game_state SET barony_left_at = ?, last_updated = ? "
          "WHERE character_id = ?;"
       << timestamp << timestamp << character_id;
}

    GameSessionRow create_game_session(sqlite::database& db, int character_id, const std::string& mini_game, int level_id, int difficulty, int total_rounds, int starting_gold, int round_gold_limit, int64_t timestamp) {
        GameSessionRow row;
        row.character_id = character_id;
        row.mini_game = mini_game;
        row.level_id = level_id;
        row.difficulty = difficulty;
        row.total_rounds = total_rounds;

        row.lives = 1;
        row.gold = starting_gold;
        row.round_gold_limit = round_gold_limit;
        row.current_round = 0;
        row.started_at = timestamp;
        row.last_activity = timestamp;
        row.placements = "[]";

        db << "INSERT INTO game_sessions "
              "(character_id, mini_game, level_id, started_at, last_activity, "
              "total_rounds, current_round, difficulty, lives, gold, round_gold_limit, state, placements) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 'active', '[]');"
           << character_id << mini_game << level_id
           << timestamp << timestamp
           << row.total_rounds << row.current_round
           << difficulty << row.lives << row.gold << row.round_gold_limit;

        row.id = db.last_insert_rowid();
        return row;
    }

    std::optional<GameSessionRow> get_game_session_any(sqlite::database& db, int session_id) {
        GameSessionRow row;
        bool found = false;

        db << "SELECT id, character_id, mini_game, level_id, started_at, last_activity, "
              "total_rounds, current_round, difficulty, lives, gold, round_gold_limit, state, placements, "
              "last_td_request_id, last_td_response, map_json "
              "FROM game_sessions WHERE id = ?;"
           << session_id
           >> [&](int id, int cid, std::string mini_game, int level_id,
                  int64_t started_at, int64_t last_activity,
                  int total_rounds, int current_round, int difficulty,
                  int lives, int gold, int round_gold_limit, std::string state,
                  std::string placements, std::string last_td_request_id,
                  std::string last_td_response, std::string map_json) {
                row.id = id;
                row.character_id = cid;
                row.mini_game = mini_game;
                row.level_id = level_id;
                row.started_at = started_at;
                row.last_activity = last_activity;
                row.total_rounds = total_rounds;
                row.current_round = current_round;
                row.difficulty = difficulty;
                row.lives = lives;
                row.gold = gold;
                row.round_gold_limit = round_gold_limit;
                row.state = state;
                row.placements = placements;
                row.last_td_request_id = last_td_request_id;
                row.last_td_response = last_td_response;
                row.map_json = map_json;
                found = true;
            };

        if (!found) return std::nullopt;
        return row;
    }

    std::optional<GameSessionRow> get_game_session(sqlite::database& db, int session_id) {
        auto row = get_game_session_any(db, session_id);
        if (!row || row->state != "active") return std::nullopt;
        return row;
    }

    std::optional<GameSessionRow> get_active_session(sqlite::database& db, int character_id, const std::string& mini_game) {
        GameSessionRow row;
        bool found = false;

        db << "SELECT id, character_id, mini_game, level_id, started_at, last_activity, "
              "total_rounds, current_round, difficulty, lives, gold, round_gold_limit, state, placements, "
              "last_td_request_id, last_td_response, map_json "
              "FROM game_sessions "
              "WHERE character_id = ? AND mini_game = ? AND state = 'active' "
              "ORDER BY id DESC LIMIT 1;"
           << character_id << mini_game
           >> [&](int id, int cid, std::string mg, int level_id,
                  int64_t started_at, int64_t last_activity,
                  int total_rounds, int current_round, int difficulty,
                  int lives, int gold, int round_gold_limit, std::string st,
                  std::string placements, std::string last_td_request_id,
                  std::string last_td_response, std::string map_json) {
                row.id = id;
                row.character_id = cid;
                row.mini_game = mg;
                row.level_id = level_id;
                row.started_at = started_at;
                row.last_activity = last_activity;
                row.total_rounds = total_rounds;
                row.current_round = current_round;
                row.difficulty = difficulty;
                row.lives = lives;
                row.gold = gold;
                row.round_gold_limit = round_gold_limit;
                row.state = st;
                row.placements = placements;
                row.last_td_request_id = last_td_request_id;
                row.last_td_response = last_td_response;
                row.map_json = map_json;
                found = true;
            };

        if (!found) return std::nullopt;
        return row;
    }

    bool update_game_session(sqlite::database& db, int session_id, int lives, int gold, const std::string& state, int64_t timestamp, const std::string& placements) {
        try {
            if (placements.empty()) {
                db << "UPDATE game_sessions SET lives = ?, gold = ?, state = ?, "
                      "last_activity = ?, current_round = current_round + 1 "
                      "WHERE id = ?;"
                   << lives << gold << state << timestamp << session_id;
            } else {
                db << "UPDATE game_sessions SET lives = ?, gold = ?, state = ?, "
                      "last_activity = ?, current_round = current_round + 1, "
                      "placements = ? "
                      "WHERE id = ?;"
                   << lives << gold << state << timestamp << placements << session_id;
            }
            return true;
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to update game session " << session_id << ": " << e.what() << std::endl;
            return false;
        }
    }

    bool complete_game_session(sqlite::database& db, int session_id, int lives, int gold,
                               const std::string& state, int64_t timestamp,
                               const std::string& placements,
                               const std::string& request_id,
                               const std::string& response_json,
                               const std::string& spawn_schedule_json) {
        try {
            if (spawn_schedule_json.empty()) {
                db << "UPDATE game_sessions SET lives = ?, gold = ?, state = ?, "
                      "last_activity = ?, current_round = current_round + 1, "
                      "placements = ?, last_td_request_id = ?, "
                      "last_td_response = ? "
                      "WHERE id = ?;"
                   << lives << gold << state << timestamp << placements
                   << request_id << response_json << session_id;
            } else {
                db << "UPDATE game_sessions SET lives = ?, gold = ?, state = ?, "
                      "last_activity = ?, current_round = current_round + 1, "
                      "placements = ?, last_td_request_id = ?, "
                      "last_td_response = ?, current_spawn_schedule = ? "
                      "WHERE id = ?;"
                   << lives << gold << state << timestamp << placements
                   << request_id << response_json << spawn_schedule_json << session_id;
            }
            return true;
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to complete game session "
                      << session_id << ": " << e.what() << std::endl;
            return false;
        }
    }

    void store_session_map(sqlite::database& db, int session_id, const nlohmann::json& map_metadata) {
        try {
            db << "UPDATE game_sessions SET map_json = ? WHERE id = ?;"
               << map_metadata.dump() << session_id;
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to store map snapshot for session "
                      << session_id << ": " << e.what() << std::endl;
        }
    }

    void store_spawn_schedule(sqlite::database& db, int session_id, const nlohmann::json& schedule) {
        try {
            std::string serialized = schedule.dump();
            db << "UPDATE game_sessions SET current_spawn_schedule = ? WHERE id = ?;"
               << serialized << session_id;
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to store spawn schedule for session "
                      << session_id << ": " << e.what() << std::endl;
        }
    }

    nlohmann::json load_spawn_schedule(sqlite::database& db, int session_id) {
        try {
            std::string serialized;
            bool found = false;
            db << "SELECT current_spawn_schedule FROM game_sessions WHERE id = ?;"
               << session_id
               >> [&](std::string val) {
                    serialized = val;
                    found = true;
                };
            if (!found || serialized.empty()) return nlohmann::json();
            return json_helpers::parse_json_or(serialized, nlohmann::json());
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to load spawn schedule for session "
                      << session_id << ": " << e.what() << std::endl;
            return nlohmann::json();
        }
    }

    WeedingSessionRow create_weeding_session(sqlite::database& db, int character_id, int level_id, int64_t timestamp, const nlohmann::json& session_json) {
        WeedingSessionRow row;
        row.character_id = character_id;
        row.level_id = level_id;
        row.started_at = timestamp;
        row.last_activity = timestamp;
        row.state = "active";
        row.session_json = session_json;

        std::string serialized = session_json.dump();
        db << "INSERT INTO weeding_sessions "
              "(character_id, level_id, started_at, last_activity, state, session_json) "
              "VALUES (?, ?, ?, ?, 'active', ?);"
           << character_id << level_id << timestamp << timestamp << serialized;

        row.id = db.last_insert_rowid();
        return row;
    }

    std::optional<WeedingSessionRow> get_weeding_session(sqlite::database& db, int session_id) {
        WeedingSessionRow row;
        bool found = false;

        db << "SELECT id, character_id, level_id, started_at, last_activity, state, session_json "
              "FROM weeding_sessions WHERE id = ? AND state = 'active';"
           << session_id
           >> [&](int id, int cid, int level_id,
                  int64_t started_at, int64_t last_activity,
                  std::string state, std::string session_json_str) {
                row.id = id;
                row.character_id = cid;
                row.level_id = level_id;
                row.started_at = started_at;
                row.last_activity = last_activity;
                row.state = state;
                row.session_json =
                    json_helpers::parse_json_object_or_empty(session_json_str);
                found = true;
            };

        if (!found) return std::nullopt;
        return row;
    }

    std::optional<WeedingSessionRow> get_active_weeding_session(sqlite::database& db, int character_id) {
        WeedingSessionRow row;
        bool found = false;

        db << "SELECT id, character_id, level_id, started_at, last_activity, state, session_json "
              "FROM weeding_sessions WHERE character_id = ? AND state = 'active' "
              "ORDER BY id DESC LIMIT 1;"
           << character_id
           >> [&](int id, int cid, int level_id,
                  int64_t started_at, int64_t last_activity,
                  std::string state, std::string session_json_str) {
                row.id = id;
                row.character_id = cid;
                row.level_id = level_id;
                row.started_at = started_at;
                row.last_activity = last_activity;
                row.state = state;
                row.session_json =
                    json_helpers::parse_json_object_or_empty(session_json_str);
                found = true;
            };

        if (!found) return std::nullopt;
        return row;
    }

    bool update_weeding_session(sqlite::database& db, int session_id, const nlohmann::json& session_json, const std::string& state, int64_t timestamp) {
        try {
            std::string serialized = session_json.dump();
            db << "UPDATE weeding_sessions SET session_json = ?, state = ?, last_activity = ? WHERE id = ?;"
               << serialized << state << timestamp << session_id;
            return true;
        } catch (const std::exception& e) {
            std::cerr << "[PlayerStateDB] Failed to update weeding session " << session_id << ": " << e.what() << std::endl;
            return false;
        }
    }

} // namespace player_state_db
