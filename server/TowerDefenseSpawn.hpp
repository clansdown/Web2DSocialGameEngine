#pragma once
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <vector>

using json = nlohmann::json;

/** Board-space dimensions used by the Tower Defense client. */
inline constexpr double TD_BOARD_WIDTH = 1400.0;
inline constexpr double TD_BOARD_HEIGHT = 780.0;

/** Spawn-point selection mode for a TD wave-template group. */
enum class td_spawn_point_selector_kind {
    automatic,
    numeric_index,
    first,
    last,
    shortest,
    longest
};

/** Optional explicit spawn-point selector parsed from a template group. */
struct td_spawn_point_selector {
    td_spawn_point_selector_kind kind = td_spawn_point_selector_kind::automatic;
    long long one_based_index = 0;
};

/** Normalized spawn points plus parallel board-space route lengths. */
struct td_spawn_context {
    json spawn_points = json::array();
    std::vector<std::optional<double>> path_lengths_px;
};

/** Per-round allocator state for spawn-point assignment. */
struct td_spawn_point_allocator {
    const td_spawn_context* context = nullptr;
    std::vector<int> use_counts;
};

/** Builds a spawn context from normalized map metadata. */
td_spawn_context build_td_spawn_context(const json& map_metadata);

/**
 * Parses a group's optional `spawn_point` field.
 * Returns automatic when absent, or nullopt when invalid or combined with
 * spawn_point_mode "each".
 */
std::optional<td_spawn_point_selector> parse_td_spawn_point_selector(
    const json& group);

/** Resolves a deterministic selector to a 0-based index, or -1 with no points. */
int resolve_td_spawn_selector_index(
    const td_spawn_context& context,
    const td_spawn_point_selector& selector);

/** Initializes the allocator counts for a map spawn context. */
void td_spawn_point_allocator_init(
    td_spawn_point_allocator& allocator,
    const td_spawn_context& context);

/** Reads a spawn point's numeric priority (default 1.0). */
double td_spawn_point_priority(const json& spawn_point);

/**
 * Assigns one least-used spawn point (priority-weighted ties) and records the
 * use. Returns -1 when the map has no spawn points.
 */
int td_alloc_spawn_point_single_index(
    td_spawn_point_allocator& allocator,
    std::mt19937& rng);

/** Assigns every spawn point once for an expanding "each" group. */
std::vector<int> td_alloc_spawn_points_each_indices(
    td_spawn_point_allocator& allocator);

/**
 * Assigns the point indices for one template group.
 * nullopt = invalid selector/mode combination; empty = no map spawn points.
 */
std::optional<std::vector<int>> assign_td_group_spawn_points(
    td_spawn_point_allocator& allocator,
    const td_spawn_point_selector& selector,
    bool each_mode,
    std::mt19937& rng);
