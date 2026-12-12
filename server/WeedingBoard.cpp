#include "WeedingBoard.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <set>
#include <stdexcept>

namespace weeding_board {

namespace {

constexpr double kCanvasWidth = 1600.0;
constexpr double kCanvasHeight = 900.0;

uint64_t fnv1a_64(uint64_t value) {
    uint64_t hash = 1469598103934665603ULL;
    for (int i = 0; i < 8; ++i) {
        hash ^= (value >> (i * 8)) & 0xFFULL;
        hash *= 1099511628211ULL;
    }
    return hash;
}

int cell_index(const dimensions& dims, int x, int y) {
    return y * dims.cols + x;
}

std::vector<bool> reachable_from_bottom(
    const nlohmann::json& board,
    const dimensions& dims) {
    std::vector<bool> reached(static_cast<size_t>(dims.cols * dims.rows), false);
    if (dims.cols <= 0 || dims.rows <= 0) return reached;

    std::deque<std::pair<int, int>> queue;
    const int bottom = dims.rows - 1;
    for (int x = 0; x < dims.cols; ++x) {
        if (is_blocked_cell(board[bottom][x])) continue;
        reached[cell_index(dims, x, bottom)] = true;
        queue.push_back({x, bottom});
    }

    const int dx[] = {0, 0, -1, 1};
    const int dy[] = {1, -1, 0, 0};
    while (!queue.empty()) {
        const auto [x, y] = queue.front();
        queue.pop_front();
        for (int d = 0; d < 4; ++d) {
            const int nx = x + dx[d];
            const int ny = y + dy[d];
            if (nx < 0 || nx >= dims.cols || ny < 0 || ny >= dims.rows) continue;
            const int idx = cell_index(dims, nx, ny);
            if (reached[idx]) continue;
            if (is_blocked_cell(board[ny][nx])) continue;
            reached[idx] = true;
            queue.push_back({nx, ny});
        }
    }
    return reached;
}

} // namespace

double live_area_aspect(const nlohmann::json& map_meta) {
    if (!map_meta.contains("grid_bounds") || !map_meta["grid_bounds"].is_object()) {
        return 0.0;
    }
    const auto& bounds = map_meta["grid_bounds"];
    const double width = bounds.value("width", 0.0);
    const double height = bounds.value("height", 0.0);
    if (width <= 0.0 || height <= 0.0) return 0.0;
    return (width * kCanvasWidth) / (height * kCanvasHeight);
}

double aspect_error(double live_aspect, int cols, int rows) {
    if (live_aspect <= 0.0 || cols <= 0 || rows <= 0) {
        return std::numeric_limits<double>::infinity();
    }
    const double grid_aspect = static_cast<double>(cols) / static_cast<double>(rows);
    return std::abs((grid_aspect / live_aspect) - 1.0);
}

bool board_shape_fits(const settings& cfg, double live_aspect, int cols, int rows) {
    return aspect_error(live_aspect, cols, rows) <= cfg.aspect_ratio_tolerance;
}

bool board_dimensions_valid(const settings& cfg, const dimensions& dims) {
    return dims.cols >= cfg.min_grid_dimension &&
           dims.rows >= cfg.min_grid_dimension &&
           dims.cols <= cfg.max_grid_dimension &&
           dims.rows <= cfg.max_grid_dimension;
}

std::vector<dimensions> generate_shape_candidates(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect) {
    std::vector<dimensions> candidates;
    if (rule.base_cols <= 0 || rule.base_rows <= 0 || live_aspect <= 0.0) {
        return candidates;
    }

    const int min_da = -std::max(0, rule.max_col_delta);
    const int max_da = std::max(0, rule.max_col_delta);
    const int min_db = -std::max(0, rule.max_row_delta);
    const int max_db = std::max(0, rule.max_row_delta);

    for (int da = min_da; da <= max_da; ++da) {
        for (int db = min_db; db <= max_db; ++db) {
            const dimensions dims{rule.base_cols + da, rule.base_rows + db};
            if (!board_dimensions_valid(cfg, dims)) continue;
            if (!board_shape_fits(cfg, live_aspect, dims.cols, dims.rows)) continue;
            candidates.push_back(dims);
        }
    }

    std::sort(candidates.begin(), candidates.end(), [](const dimensions& a, const dimensions& b) {
        const int a_tiles = a.cols * a.rows;
        const int b_tiles = b.cols * b.rows;
        if (a_tiles != b_tiles) return a_tiles < b_tiles;
        if (a.cols != b.cols) return a.cols < b.cols;
        return a.rows < b.rows;
    });
    return candidates;
}

std::optional<dimensions> resolve_campaign_shape(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect,
    int level_id) {
    const auto candidates = generate_shape_candidates(cfg, rule, live_aspect);
    if (candidates.empty()) return std::nullopt;
    const uint64_t hash = fnv1a_64(static_cast<uint64_t>(level_id));
    return candidates[hash % candidates.size()];
}

std::vector<board_option> generate_ongoing_options(
    const settings& cfg,
    const shape_rule& rule,
    double live_aspect,
    int tiles_per_reward_pence) {
    std::vector<board_option> options;
    for (const auto& dims : generate_shape_candidates(cfg, rule, live_aspect)) {
        board_option option;
        option.dims = dims;
        option.tile_count = tile_count(dims);
        option.reward_pence = reward_pence_for_tiles(option.tile_count, tiles_per_reward_pence);
        options.push_back(option);
    }
    return options;
}

int tile_count(const dimensions& dims) {
    return dims.cols * dims.rows;
}

int reward_pence_for_tiles(int tiles, int tiles_per_reward_pence) {
    if (tiles_per_reward_pence <= 0) return 1;
    return std::max(1, tiles / tiles_per_reward_pence);
}

nlohmann::json initialize_empty_board(const dimensions& dims) {
    nlohmann::json board = nlohmann::json::array();
    for (int y = 0; y < dims.rows; ++y) {
        nlohmann::json row = nlohmann::json::array();
        for (int x = 0; x < dims.cols; ++x) {
            nlohmann::json cell = nlohmann::json::object();
            cell["plant_type"] = nullptr;
            cell["progress"] = 0;
            cell["actions_needed"] = 0;
            cell["is_smother_crop"] = false;
            cell["is_blocked"] = false;
            cell["is_accessible"] = false;
            row.push_back(cell);
        }
        board.push_back(row);
    }
    return board;
}

void apply_explicit_rocks(
    nlohmann::json& board,
    const dimensions& dims,
    const std::vector<std::pair<int, int>>& rocks) {
    for (const auto& [x, y] : rocks) {
        if (x < 0 || x >= dims.cols || y < 0 || y >= dims.rows) {
            throw std::runtime_error("Rock placement is outside the board");
        }
        board[y][x]["is_blocked"] = true;
    }
}

void generate_rocks(
    nlohmann::json& board,
    const dimensions& dims,
    double rock_probability,
    const std::vector<plant_placement>& explicit_plants,
    int min_open_bottom_cells,
    std::mt19937& rng) {
    if (rock_probability <= 0.0) return;

    std::set<std::pair<int, int>> protected_cells;
    for (const auto& placement : explicit_plants) {
        protected_cells.insert({placement.x, placement.y});
    }

    std::vector<std::pair<int, int>> candidates;
    candidates.reserve(static_cast<size_t>(dims.cols * dims.rows));
    for (int y = 0; y < dims.rows; ++y) {
        for (int x = 0; x < dims.cols; ++x) {
            if (protected_cells.count({x, y}) > 0) continue;
            candidates.push_back({x, y});
        }
    }
    std::shuffle(candidates.begin(), candidates.end(), rng);

    std::uniform_real_distribution<double> dist(0.0, 1.0);
    for (const auto& [x, y] : candidates) {
        if (dist(rng) < rock_probability) {
            try_place_rock(board, dims, x, y, min_open_bottom_cells);
        }
    }
}

int open_bottom_cell_count(const nlohmann::json& board, const dimensions& dims) {
    if (dims.cols <= 0 || dims.rows <= 0) return 0;
    const int bottom = dims.rows - 1;
    int open = 0;
    for (int x = 0; x < dims.cols; ++x) {
        if (!is_blocked_cell(board[bottom][x])) ++open;
    }
    return open;
}

int count_blocked_cells(const nlohmann::json& board, const dimensions& dims) {
    if (dims.cols <= 0 || dims.rows <= 0) return 0;
    int blocked = 0;
    for (int y = 0; y < dims.rows; ++y) {
        for (int x = 0; x < dims.cols; ++x) {
            if (is_blocked_cell(board[y][x])) ++blocked;
        }
    }
    return blocked;
}

bool all_non_rock_cells_reachable(const nlohmann::json& board, const dimensions& dims) {
    if (dims.cols <= 0 || dims.rows <= 0) return false;

    int total_non_rock = 0;
    for (int y = 0; y < dims.rows; ++y) {
        for (int x = 0; x < dims.cols; ++x) {
            if (!is_blocked_cell(board[y][x])) ++total_non_rock;
        }
    }
    if (total_non_rock == 0) return true;

    const auto reached = reachable_from_bottom(board, dims);
    int reached_count = 0;
    for (int y = 0; y < dims.rows; ++y) {
        for (int x = 0; x < dims.cols; ++x) {
            if (is_blocked_cell(board[y][x])) continue;
            if (reached[cell_index(dims, x, y)]) ++reached_count;
        }
    }
    return reached_count == total_non_rock;
}

bool board_topology_is_valid(
    const nlohmann::json& board,
    const dimensions& dims,
    int min_open_bottom_cells) {
    if (dims.cols <= 0 || dims.rows <= 0) return false;
    const int min_open = std::min(std::max(0, min_open_bottom_cells), dims.cols);
    return open_bottom_cell_count(board, dims) >= min_open &&
           all_non_rock_cells_reachable(board, dims);
}

bool try_place_rock(
    nlohmann::json& board,
    const dimensions& dims,
    int x,
    int y,
    int min_open_bottom_cells) {
    if (x < 0 || x >= dims.cols || y < 0 || y >= dims.rows) return false;
    if (is_blocked_cell(board[y][x])) return false;

    board[y][x]["is_blocked"] = true;
    if (board_topology_is_valid(board, dims, min_open_bottom_cells)) {
        return true;
    }
    board[y][x]["is_blocked"] = false;
    return false;
}

bool is_blocked_cell(const nlohmann::json& cell) {
    return cell.contains("is_blocked") && cell["is_blocked"].is_boolean() &&
           cell["is_blocked"].get<bool>();
}

} // namespace weeding_board
