#pragma once
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>
#include <cmath>

using json = nlohmann::json;

bool pointInCircle(double px, double py, double cx, double cy, double r);

bool pointInPolygon(double px, double py, const std::vector<std::pair<double, double>>& verts);

struct PathBufferCircle {
    double cx;
    double cy;
    double r;
};

std::vector<PathBufferCircle> generatePathBuffers(const json& path, double bufferR);

struct PlacementValidationResult {
    bool valid;
    std::string error;
};

/** Board dimensions used by the Tower Defense client. */
inline constexpr double k_td_board_width = 1400.0;
inline constexpr double k_td_board_height = 780.0;

/** Placement geometry resolved from one tower/unit config entry. */
struct TdPlacementRule {
    double exclusion_radius = 0.0;
    std::optional<double> path_clearance;
    double anchor_x = 0.5;
    double anchor_y = 1.0;
    double width = 48.0;
    double height = 48.0;
};

PlacementValidationResult validateTDPlacement(
    double x,
    double y,
    const std::string& config_id,
    const json& map_metadata,
    const json& client_placements,
    const std::string& exclude_id,
    const json& towers_config,
    const json& units_config);

double getPlacementCost(const json& towers, const json& units, const std::string& config_id);