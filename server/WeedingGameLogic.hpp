#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <set>
#include <random>
#include "GameConfigCache.hpp"
#include "WeedingBoard.hpp"

// Forward declare sqlite
namespace sqlite { class database; }

struct WeedingActionRequest {
    std::string action_type;  // "use_tool", "switch_tool", "plant", "forfeit"
    std::string tool_id;
    int target_x = -1;
    int target_y = -1;
    std::string crop_id;
};

struct WeedingActionResult {
    bool valid = false;
    std::string error;
    int round = 1;
    int actions_remaining = 2;
    std::string equipped_tool;
    std::vector<nlohmann::json> board_changes;  // delta rows, not full board
    bool won = false;
    int score = 0;
    int par = 0;
    std::string message;
    std::string message_id;
};

namespace weeding_logic {

// Initialize a fresh board for a given level instance. Rocks are either the
// explicit authored list or procedurally generated from rock_probability.
nlohmann::json initialize_board(
    const config_snapshot& config_cache,
    const weeding_board::dimensions& dims,
    const std::vector<std::pair<int, int>>& explicit_rocks,
    const std::vector<weeding_board::plant_placement>& explicit_plants,
    int difficulty,
    const nlohmann::json& allowed_weeds,
    double rock_probability,
    int min_open_bottom_cells,
    std::mt19937& rng
);

// Compute accessibility mask (flood-fill from bottom row through empty/smother squares)
void compute_accessibility(nlohmann::json& board, const weeding_board::dimensions& dims);

// Estimate how many rounds par should be to clear all weeds
// Includes tool switch costs (+1 per unique weed type per row) and
// compounding plant spread penalty: base * (1 + weighted_spread)^2
int estimate_weed_clearing_rounds(
    const nlohmann::json& board,
    const weeding_board::dimensions& dims,
    const nlohmann::json& plants_config,
    int difficulty);

// Validate that a target square is accessible
bool is_accessible(
    const nlohmann::json& board,
    const weeding_board::dimensions& dims,
    int x,
    int y);

// Process a single action and return updated state
WeedingActionResult process_action(
    const config_snapshot& config_cache,
    nlohmann::json& session_json,
    const WeedingActionRequest& action,
    std::mt19937& rng,
    bool track_changes = true
);

// Run plant spread on empty squares
void run_plant_spread(
    nlohmann::json& board,
    const weeding_board::dimensions& dims,
    const nlohmann::json& plants_config,
    std::mt19937& rng);

// Check win: no non-blocked cell has a weed (empty or smother crop = win)
bool check_win(const nlohmann::json& board, const weeding_board::dimensions& dims);

// Extract board_changes from a diff between old and new board states
std::vector<nlohmann::json> extract_board_changes(
    const nlohmann::json& old_board,
    const nlohmann::json& new_board,
    const weeding_board::dimensions& dims);

} // namespace weeding_logic
