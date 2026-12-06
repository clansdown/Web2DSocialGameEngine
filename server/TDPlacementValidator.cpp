#include "TDPlacementValidator.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <vector>
#include <cmath>
#include <iostream>

using json = nlohmann::json;

bool pointInCircle(double px, double py, double cx, double cy, double r) {
    double dx = px - cx, dy = py - cy;
    return dx * dx + dy * dy <= r * r;
}

bool pointInPolygon(double px, double py, const std::vector<std::pair<double, double>>& verts) {
    bool inside = false;
    for (size_t i = 0, j = verts.size() - 1; i < verts.size(); j = i++) {
        double xi = verts[i].first, yi = verts[i].second;
        double xj = verts[j].first, yj = verts[j].second;
        if ((yi > py) != (yj > py) &&
            px < (xj - xi) * (py - yi) / (yj - yi) + xi) {
            inside = !inside;
        }
    }
    return inside;
}

std::vector<PathBufferCircle> generatePathBuffers(const json& path, double bufferR) {
    std::vector<PathBufferCircle> zones;
    auto wps = path["waypoints"];
    for (auto& wp : wps) {
        double x = wp["x"].get<double>();
        double y = wp["y"].get<double>();
        zones.push_back({x, y, bufferR});
    }
    for (size_t i = 1; i < wps.size(); i++) {
        double px = wps[i - 1]["x"].get<double>();
        double py = wps[i - 1]["y"].get<double>();
        double cx = wps[i]["x"].get<double>();
        double cy = wps[i]["y"].get<double>();
        double segLen = std::hypot(cx - px, cy - py);
        int steps = static_cast<int>(std::ceil(segLen / (bufferR * 0.6)));
        for (int s = 1; s < steps; s++) {
            double t = static_cast<double>(s) / steps;
            zones.push_back({px + (cx - px) * t, py + (cy - py) * t, bufferR});
        }
    }
    return zones;
}

static void parseVertices(const json& zone, std::vector<std::pair<double, double>>& verts) {
    verts.clear();
    if (!zone.contains("vertices") || !zone["vertices"].is_array()) return;
    for (auto& v : zone["vertices"]) {
        if (!v.is_object() || !v.contains("x") || !v.contains("y")) continue;
        verts.emplace_back(v["x"].get<double>(), v["y"].get<double>());
    }
}

/**
 * Looks up one placement's display geometry from the tower/unit catalogs.
 * Unknown ids are rejected so a client cannot invent arbitrary pieces.
 */
static std::optional<TdPlacementRule> lookup_td_placement_rule(
    const json& towers_config,
    const json& units_config,
    const std::string& config_id)
{
    if (config_id.empty()) return std::nullopt;

    const json* entry = nullptr;
    // Match the client's merged catalog lookup (units override towers when an
    // id appears in both).
    for (const auto& [configs, category] : {
             std::pair<const json*, const char*>{&units_config, "units"},
             std::pair<const json*, const char*>{&towers_config, "towers"}}) {
        if (!configs->is_object() || !configs->contains(category)) continue;
        const auto& catalog = (*configs)[category];
        if (!catalog.is_object() || !catalog.contains(config_id)) continue;
        entry = &catalog[config_id];
        break;
    }
    if (!entry || !entry->is_object()) return std::nullopt;

    TdPlacementRule rule;
    if (entry->contains("exclusion_radius") &&
        (*entry)["exclusion_radius"].is_number()) {
        rule.exclusion_radius =
            std::max(0.0, (*entry)["exclusion_radius"].get<double>());
    }
    if (entry->contains("path_clearance") &&
        (*entry)["path_clearance"].is_number()) {
        rule.path_clearance = (*entry)["path_clearance"].get<double>();
    }
    if (entry->contains("anchor") && (*entry)["anchor"].is_object()) {
        const auto& anchor = (*entry)["anchor"];
        if (anchor.contains("x") && anchor["x"].is_number()) {
            rule.anchor_x = anchor["x"].get<double>();
        }
        if (anchor.contains("y") && anchor["y"].is_number()) {
            rule.anchor_y = anchor["y"].get<double>();
        }
    }
    if (entry->contains("width") && (*entry)["width"].is_number()) {
        rule.width = std::max(1.0, (*entry)["width"].get<double>());
    }
    if (entry->contains("height") && (*entry)["height"].is_number()) {
        rule.height = std::max(1.0, (*entry)["height"].get<double>());
    }
    return rule;
}

/** Converts a stored visual centre to the logical placement point. */
static void td_logical_point(double center_x, double center_y,
                             const TdPlacementRule& rule,
                             double& logical_x, double& logical_y) {
    logical_x = center_x + rule.width * (rule.anchor_x - 0.5);
    logical_y = center_y + rule.height * (rule.anchor_y - 0.5);
}

PlacementValidationResult validateTDPlacement(
    double x,
    double y,
    const std::string& config_id,
    const json& map_metadata,
    const json& client_placements,
    const std::string& exclude_id,
    const json& towers_config,
    const json& units_config)
{
    const auto rule = lookup_td_placement_rule(towers_config, units_config, config_id);
    if (!rule.has_value()) {
        return {false, "Unknown placement config"};
    }

    double logical_x = 0.0;
    double logical_y = 0.0;
    td_logical_point(x, y, *rule, logical_x, logical_y);

    // 1. Board bounds on the logical point.
    if (logical_x < 0.0 || logical_y < 0.0 ||
        logical_x >= k_td_board_width || logical_y >= k_td_board_height) {
        return {false, "Placement outside board bounds"};
    }

    // 2. Check map exclusion zones (server data is normalized 0..1).
    if (map_metadata.contains("exclusion_zones") &&
        map_metadata["exclusion_zones"].is_array()) {
        for (auto& zone : map_metadata["exclusion_zones"]) {
            std::string type = zone.value("type", "");
            if (type == "circle") {
                double cx = zone.value("center_x", 0.0) * k_td_board_width;
                double cy = zone.value("center_y", 0.0) * k_td_board_height;
                double r = zone.value("radius", 0.0) * k_td_board_width;
                if (pointInCircle(logical_x, logical_y, cx, cy, r)) {
                    return {false, "Placement inside exclusion zone"};
                }
            } else if (type == "polygon" && zone.contains("vertices")) {
                std::vector<std::pair<double, double>> verts;
                parseVertices(zone, verts);
                for (auto& v : verts) {
                    v.first *= k_td_board_width;
                    v.second *= k_td_board_height;
                }
                if (verts.size() >= 3 &&
                    pointInPolygon(logical_x, logical_y, verts)) {
                    return {false, "Placement inside exclusion zone"};
                }
            }
        }
    }

    // 3. Check sampled path buffers (normalized waypoints → board units).
    constexpr double bufferR = 30.0;
    constexpr double path_clearance_tolerance = 0.001;
    if (map_metadata.contains("paths") && map_metadata["paths"].is_array()) {
        for (auto& path : map_metadata["paths"]) {
            if (!path.is_object() || !path.contains("waypoints") ||
                !path["waypoints"].is_array()) {
                continue;
            }
            json scaled_path = path;
            for (auto& wp : scaled_path["waypoints"]) {
                if (!wp.is_object() || !wp.contains("x") || !wp.contains("y")) {
                    continue;
                }
                wp["x"] = wp["x"].get<double>() * k_td_board_width;
                wp["y"] = wp["y"].get<double>() * k_td_board_height;
            }
            auto buffers = generatePathBuffers(scaled_path, bufferR);
            for (auto& pb : buffers) {
                const double effectiveR = rule->path_clearance.has_value()
                    ? std::max(0.0, *rule->path_clearance - path_clearance_tolerance)
                    : std::max(pb.r, rule->exclusion_radius / 2.0);
                if (pointInCircle(logical_x, logical_y, pb.cx, pb.cy, effectiveR)) {
                    return {false, "Placement blocked by path buffer"};
                }
            }
        }
    }

    // 4. Check overlap with other placed combatants (same client geometry).
    if (client_placements.is_array()) {
        for (auto& p : client_placements) {
            if (!p.is_object()) continue;
            std::string pid = p.value("id", "");
            if (pid == exclude_id) continue;
            std::string other_config_id = p.value("config_id", "");
            const auto other_rule = lookup_td_placement_rule(
                towers_config, units_config, other_config_id);
            if (!other_rule.has_value()) continue;

            double px = p.value("x", 0.0);
            double py = p.value("y", 0.0);
            double other_logical_x = 0.0;
            double other_logical_y = 0.0;
            td_logical_point(px, py, *other_rule, other_logical_x, other_logical_y);
            const double combinedR = std::max(
                other_rule->exclusion_radius, rule->exclusion_radius);
            if (combinedR > 0.0 &&
                std::hypot(other_logical_x - logical_x,
                           other_logical_y - logical_y) < combinedR) {
                return {false, "Placement overlaps existing unit"};
            }
        }
    }

    return {true, ""};
}

double getPlacementCost(const json& towers, const json& units, const std::string& config_id) {
    // Match the client's merged catalog lookup (units override towers when an
    // id appears in both).
    if (units.contains("units") && units["units"].contains(config_id)) {
        auto& entry = units["units"][config_id];
        if (entry.contains("cost") && entry["cost"].is_array() && !entry["cost"].empty()) {
            return entry["cost"][0].value("gold", 0);
        }
    }
    if (towers.contains("towers") && towers["towers"].contains(config_id)) {
        auto& entry = towers["towers"][config_id];
        if (entry.contains("cost") && entry["cost"].is_array() && !entry["cost"].empty()) {
            return entry["cost"][0].value("gold", 0);
        }
    }
    return 0.0;
}
