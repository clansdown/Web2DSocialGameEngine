#pragma once

#include <nlohmann/json.hpp>

#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace weeding_board {

struct dimensions {
    int cols = 0;
    int rows = 0;
};

/**
 * Authored render frame for a cell-sized sprite.
 *
 * The client stretches art into `cell + 2 * overlap` rather than preserving
 * aspect ratio, so this is what makes a board sprite overhang its cell.
 * Plants author the same four values per plant; the rock sprite uses one
 * shared block because every rock cell draws the same art.
 */
struct sprite_box {
    int render_width = 192;
    int render_height = 192;
    int overlap_x = 30;
    int overlap_y = 30;
};

struct settings {
    double aspect_ratio_tolerance = 0.30;
    int min_grid_dimension = 3;
    int max_grid_dimension = 12;
    double default_rock_probability = 0.08;
    int min_open_bottom_cells = 2;
    std::string rock_image_file;
    sprite_box rock_sprite;
};

struct shape_rule {
    int base_cols = 0;
    int base_rows = 0;
    int max_col_delta = 0;
    int max_row_delta = 0;
};

struct board_option {
    dimensions dims;
    int tile_count = 0;
    int reward_pence = 0;
};

struct plant_placement {
    int x = 0;
    int y = 0;
    std::string plant_id;
};

/**
 * Returns the live-area aspect ratio in the client's 1600x900 virtual canvas.
 * The map's grid_bounds are normalized 0..1 fractions of that canvas.
 */
double live_area_aspect(const nlohmann::json& map_meta);

/** Relative error between a cols/rows grid aspect and the live-area aspect. */
double aspect_error(double live_aspect, int cols, int rows);

/** True when the grid shape is within the configured aspect tolerance. */
bool board_shape_fits(const settings& cfg, double live_aspect, int cols, int rows);

/** True when dimensions are positive and within configured min/max bounds. */
bool board_dimensions_valid(const settings& cfg, const dimensions& dims);

/** Enumerates valid (cols, rows) candidates around a base shape. */
std::vector<dimensions> generate_shape_candidates(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect);

/**
 * Selects a campaign shape deterministically from the level id. The same
 * level id always produces the same shape for the same config/map.
 */
std::optional<dimensions> resolve_campaign_shape(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect,
    int level_id);

/** Generates the ongoing-mode board option list. */
std::vector<board_option> generate_ongoing_options(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect,
    int tiles_per_reward_pence);

int tile_count(const dimensions& dims);
int reward_pence_for_tiles(int tiles, int tiles_per_reward_pence);

/** Builds an empty, unblocked board of rows x cols cells. */
nlohmann::json initialize_empty_board(const dimensions& dims);

/**
 * Applies authored rocks exactly. Throws std::runtime_error when a rock is out
 * of bounds. The caller must validate bottom-entry/connectivity invariants.
 */
void apply_explicit_rocks(
    nlohmann::json& board,
    const dimensions& dims,
    const std::vector<std::pair<int, int>>& rocks);

/**
 * Places procedural rocks with the given per-cell probability. Cells listed in
 * explicit_plants are protected from procedural rocks.
 */
void generate_rocks(
    nlohmann::json& board,
    const dimensions& dims,
    double rock_probability,
    const std::vector<plant_placement>& explicit_plants,
    int min_open_bottom_cells,
    std::mt19937& rng);

int open_bottom_cell_count(
    const nlohmann::json& board,
    const dimensions& dims);

/**
 * Counts rock cells (`is_blocked`) on a generated board.
 *
 * Used for kickoff diagnostics and by tests that assert a level produced no
 * rocks, without inferring it from the configured probability.
 */
int count_blocked_cells(
    const nlohmann::json& board,
    const dimensions& dims);

/** True when every non-rock cell is reachable from a non-rock bottom cell. */
bool all_non_rock_cells_reachable(
    const nlohmann::json& board,
    const dimensions& dims);

/** True when the board has the required bottom entry and full reachability. */
bool board_topology_is_valid(
    const nlohmann::json& board,
    const dimensions& dims,
    int min_open_bottom_cells);

/**
 * Attempts to place one rock. Returns false and leaves the board unchanged if
 * the placement would break bottom-entry or reachability invariants.
 */
bool try_place_rock(
    nlohmann::json& board,
    const dimensions& dims,
    int x,
    int y,
    int min_open_bottom_cells);

/** True/false helper for a single board cell. */
bool is_blocked_cell(const nlohmann::json& cell);

} // namespace weeding_board
