#include "TowerDefenseSpawn.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>

namespace {

std::optional<std::pair<double, double>> td_point_xy(const json& point) {
    if (!point.is_object()) return std::nullopt;
    auto x_it = point.find("x");
    auto y_it = point.find("y");
    if (x_it == point.end() || y_it == point.end()) return std::nullopt;
    if (!x_it->is_number() || !y_it->is_number()) return std::nullopt;
    return std::make_pair(x_it->get<double>(), y_it->get<double>());
}

std::optional<double> td_compute_path_length_px(
    const json& spawn_point,
    const json& path)
{
    if (!path.is_object()) return std::nullopt;
    auto waypoints_it = path.find("waypoints");
    if (waypoints_it == path.end() || !waypoints_it->is_array() ||
        waypoints_it->empty()) {
        return std::nullopt;
    }

    std::vector<std::pair<double, double>> points;
    const auto spawn_xy = td_point_xy(spawn_point);
    if (spawn_xy) points.push_back(*spawn_xy);
    for (const auto& waypoint : *waypoints_it) {
        const auto xy = td_point_xy(waypoint);
        if (!xy) return std::nullopt;
        points.push_back(*xy);
    }
    if (points.size() < 2) return std::nullopt;

    double length = 0.0;
    for (size_t i = 1; i < points.size(); ++i) {
        const double dx =
            (points[i].first - points[i - 1].first) * TD_BOARD_WIDTH;
        const double dy =
            (points[i].second - points[i - 1].second) * TD_BOARD_HEIGHT;
        length += std::hypot(dx, dy);
    }
    return length;
}

int td_pick_weighted_spawn_index(
    const json& spawn_points,
    const std::vector<int>& candidates,
    std::mt19937& rng)
{
    if (candidates.empty()) return -1;
    double total_weight = 0.0;
    for (int idx : candidates) {
        total_weight +=
            std::max(0.0, td_spawn_point_priority(spawn_points[idx]));
    }
    if (total_weight <= 0.0) {
        std::uniform_int_distribution<int> dist(
            0, static_cast<int>(candidates.size()) - 1);
        return candidates[dist(rng)];
    }
    std::uniform_real_distribution<double> dist(0.0, total_weight);
    double roll = dist(rng);
    for (int idx : candidates) {
        roll -= std::max(0.0, td_spawn_point_priority(spawn_points[idx]));
        if (roll <= 0.0) return idx;
    }
    return candidates.back();
}

int td_spawn_point_count(const td_spawn_point_allocator& allocator) {
    if (!allocator.context || !allocator.context->spawn_points.is_array()) {
        return 0;
    }
    return static_cast<int>(allocator.context->spawn_points.size());
}

}  // namespace

td_spawn_context build_td_spawn_context(const json& map_metadata) {
    td_spawn_context context;
    if (!map_metadata.is_object()) return context;
    auto spawn_it = map_metadata.find("spawn_points");
    if (spawn_it == map_metadata.end() || !spawn_it->is_array()) {
        return context;
    }
    context.spawn_points = *spawn_it;
    context.path_lengths_px.assign(context.spawn_points.size(), std::nullopt);

    std::unordered_map<std::string, const json*> paths_by_id;
    auto paths_it = map_metadata.find("paths");
    if (paths_it != map_metadata.end() && paths_it->is_array()) {
        for (const auto& path : *paths_it) {
            if (!path.is_object()) continue;
            auto id_it = path.find("id");
            if (id_it == path.end() || !id_it->is_string()) continue;
            paths_by_id.emplace(id_it->get<std::string>(), &path);
        }
    }

    for (size_t i = 0; i < context.spawn_points.size(); ++i) {
        const auto& spawn_point = context.spawn_points[i];
        if (!spawn_point.is_object()) continue;
        auto target_it = spawn_point.find("target_path_id");
        if (target_it == spawn_point.end() || !target_it->is_string()) {
            continue;
        }
        const auto path_it = paths_by_id.find(target_it->get<std::string>());
        if (path_it == paths_by_id.end()) continue;
        context.path_lengths_px[i] =
            td_compute_path_length_px(spawn_point, *path_it->second);
    }
    return context;
}

std::optional<td_spawn_point_selector> parse_td_spawn_point_selector(
    const json& group)
{
    if (!group.is_object() || !group.contains("spawn_point")) {
        return td_spawn_point_selector{};
    }

    auto mode_it = group.find("spawn_point_mode");
    if (mode_it != group.end() && mode_it->is_string() &&
        mode_it->get<std::string>() == "each") {
        return std::nullopt;
    }

    const auto& value = group["spawn_point"];
    if (value.is_string()) {
        const std::string name = value.get<std::string>();
        if (name == "first") {
            return td_spawn_point_selector{
                td_spawn_point_selector_kind::first, 0};
        }
        if (name == "last") {
            return td_spawn_point_selector{
                td_spawn_point_selector_kind::last, 0};
        }
        if (name == "shortest") {
            return td_spawn_point_selector{
                td_spawn_point_selector_kind::shortest, 0};
        }
        if (name == "longest") {
            return td_spawn_point_selector{
                td_spawn_point_selector_kind::longest, 0};
        }
        return std::nullopt;
    }

    if (value.is_number_unsigned()) {
        const unsigned long long number = value.get<unsigned long long>();
        if (number == 0) return std::nullopt;
        const auto max_value =
            static_cast<unsigned long long>(std::numeric_limits<long long>::max());
        return td_spawn_point_selector{
            td_spawn_point_selector_kind::numeric_index,
            static_cast<long long>(std::min(number, max_value))};
    }
    if (value.is_number_integer()) {
        const long long number = value.get<long long>();
        if (number <= 0) return std::nullopt;
        return td_spawn_point_selector{
            td_spawn_point_selector_kind::numeric_index, number};
    }
    return std::nullopt;
}

int resolve_td_spawn_selector_index(
    const td_spawn_context& context,
    const td_spawn_point_selector& selector)
{
    if (!context.spawn_points.is_array()) return -1;
    const int count = static_cast<int>(context.spawn_points.size());
    if (count <= 0) return -1;

    switch (selector.kind) {
        case td_spawn_point_selector_kind::numeric_index: {
            if (selector.one_based_index <= 0) return 0;
            const long long raw_index = selector.one_based_index - 1;
            if (raw_index >= count) return count - 1;
            return static_cast<int>(raw_index);
        }
        case td_spawn_point_selector_kind::first:
            return 0;
        case td_spawn_point_selector_kind::last:
            return count - 1;
        case td_spawn_point_selector_kind::shortest:
        case td_spawn_point_selector_kind::longest: {
            int best_index = -1;
            double best_length = 0.0;
            const bool want_shortest =
                selector.kind == td_spawn_point_selector_kind::shortest;
            for (int i = 0; i < count; ++i) {
                if (i >= static_cast<int>(context.path_lengths_px.size())) {
                    break;
                }
                if (!context.path_lengths_px[i].has_value()) continue;
                const double length = *context.path_lengths_px[i];
                if (best_index < 0 ||
                    (want_shortest ? length < best_length
                                   : length > best_length)) {
                    best_index = i;
                    best_length = length;
                }
            }
            if (best_index >= 0) return best_index;
            return want_shortest ? 0 : count - 1;
        }
        case td_spawn_point_selector_kind::automatic:
            return -1;
    }
    return -1;
}

void td_spawn_point_allocator_init(
    td_spawn_point_allocator& allocator,
    const td_spawn_context& context)
{
    allocator.context = &context;
    const int count =
        context.spawn_points.is_array()
            ? static_cast<int>(context.spawn_points.size())
            : 0;
    allocator.use_counts.assign(count, 0);
}

double td_spawn_point_priority(const json& spawn_point) {
    if (!spawn_point.is_object()) return 1.0;
    auto it = spawn_point.find("priority");
    if (it != spawn_point.end() && it->is_number()) {
        return it->get<double>();
    }
    return 1.0;
}

int td_alloc_spawn_point_single_index(
    td_spawn_point_allocator& allocator,
    std::mt19937& rng)
{
    const int count = td_spawn_point_count(allocator);
    if (count <= 0 || static_cast<int>(allocator.use_counts.size()) < count) {
        return -1;
    }
    int min_use = allocator.use_counts[0];
    for (int i = 1; i < count; ++i) {
        if (allocator.use_counts[i] < min_use) min_use = allocator.use_counts[i];
    }
    std::vector<int> candidates;
    for (int i = 0; i < count; ++i) {
        if (allocator.use_counts[i] == min_use) candidates.push_back(i);
    }
    const int picked = td_pick_weighted_spawn_index(
        allocator.context->spawn_points, candidates, rng);
    if (picked < 0) return -1;
    allocator.use_counts[picked] += 1;
    return picked;
}

std::vector<int> td_alloc_spawn_points_each_indices(
    td_spawn_point_allocator& allocator)
{
    std::vector<int> result;
    const int count = td_spawn_point_count(allocator);
    if (count <= 0 ||
        static_cast<int>(allocator.use_counts.size()) < count) {
        return result;
    }
    result.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        allocator.use_counts[i] += 1;
        result.push_back(i);
    }
    return result;
}

std::optional<std::vector<int>> assign_td_group_spawn_points(
    td_spawn_point_allocator& allocator,
    const td_spawn_point_selector& selector,
    bool each_mode,
    std::mt19937& rng)
{
    if (!allocator.context) return std::nullopt;
    if (each_mode) {
        if (selector.kind != td_spawn_point_selector_kind::automatic) {
            return std::nullopt;
        }
        return td_alloc_spawn_points_each_indices(allocator);
    }

    if (selector.kind == td_spawn_point_selector_kind::automatic) {
        const int picked = td_alloc_spawn_point_single_index(allocator, rng);
        if (picked < 0) return std::vector<int>{};
        return std::vector<int>{picked};
    }

    const int count = td_spawn_point_count(allocator);
    if (count <= 0 ||
        static_cast<int>(allocator.use_counts.size()) < count) {
        return std::vector<int>{};
    }
    const int picked =
        resolve_td_spawn_selector_index(*allocator.context, selector);
    if (picked < 0) return std::vector<int>{};
    allocator.use_counts[picked] += 1;
    return std::vector<int>{picked};
}
