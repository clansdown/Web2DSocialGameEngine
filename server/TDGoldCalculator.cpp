#include "TDGoldCalculator.hpp"
#include "TDPlacementValidator.hpp"
#include "JsonHelpers.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <iostream>

using json = nlohmann::json;

GoldCalculationResult calculateGoldForRound(
    int session_gold,
    int gold_earned,
    const json& old_placements,
    const json& new_placements,
    const json& towers_config,
    const json& units_config,
    const json& map_metadata)
{
    GoldCalculationResult result;
    result.placement_cost = 0;
    result.refund = 0;

    // Build lookup maps keyed by placement id. Non-object entries and entries
    // without a usable string id are ignored rather than throwing.
    std::unordered_map<std::string, json> old_by_id;
    json_helpers::for_each_json_object(old_placements, [&](const json& p) {
        const std::string id = json_helpers::json_string_or_empty(p, "id");
        if (!id.empty()) old_by_id[id] = p;
    });

    std::unordered_set<std::string> seen;

    // Process new placements (not in old set)
    json_helpers::for_each_json_object(new_placements, [&](const json& p) {
        if (!result.error.empty()) return;

        const std::string id = json_helpers::json_string_or_empty(p, "id");
        if (id.empty()) return;
        seen.insert(id);

        const auto new_x_opt = json_helpers::try_json_field<double>(p, "x");
        const auto new_y_opt = json_helpers::try_json_field<double>(p, "y");
        if (!new_x_opt || !new_y_opt) {
            result.error = "Placement '" + id + "' has invalid x/y";
            return;
        }
        const double new_x = *new_x_opt;
        const double new_y = *new_y_opt;

        const auto old_it = old_by_id.find(id);
        if (old_it == old_by_id.end()) {
            // Brand new placement — charge full cost
            const std::string config_id =
                json_helpers::json_string_or_empty(p, "config_id");
            const double cost =
                getPlacementCost(towers_config, units_config, config_id);
            result.placement_cost += static_cast<int>(cost);

            // Validate position
            auto vr = validateTDPlacement(
                new_x, new_y, config_id, map_metadata, new_placements, id,
                towers_config, units_config);
            if (!vr.valid) {
                result.error = "Invalid placement '" + id + "' (" + config_id + "): " + vr.error;
            }
            return;
        }

        // Existing placement — check for upgrade
        const std::string old_config =
            json_helpers::json_string_or_empty(old_it->second, "config_id");
        const std::string new_config =
            json_helpers::json_string_or_empty(p, "config_id");
        if (old_config != new_config) {
            double upgradeCost = 0.0;
            bool found_upgrade = false;

            auto check_upgrade = [&](const json& configs, const std::string& cfg_key) {
                if (!configs.is_object()) return;
                const auto category_it = configs.find(cfg_key);
                if (category_it == configs.end() || !category_it->is_object()) return;
                const auto entry_it = category_it->find(old_config);
                if (entry_it == category_it->end() || !entry_it->is_object()) return;

                const json& entry = *entry_it;
                const std::string becomes =
                    json_helpers::json_string_or_empty(entry, "becomes");
                if (becomes != new_config) return;

                const json upgrade_costs =
                    json_helpers::json_array_or_empty(entry, "upgrade_cost");
                const int old_level =
                    json_helpers::json_field_or_default<int>(old_it->second, "level", 0);
                if (old_level >= 0 &&
                    old_level < static_cast<int>(upgrade_costs.size())) {
                    const json& cost_entry = upgrade_costs[old_level];
                    if (cost_entry.is_object()) {
                        upgradeCost = json_helpers::json_field_or_default<double>(
                            cost_entry, "gold", 0.0);
                        found_upgrade = true;
                    }
                }
            };

            check_upgrade(units_config, "units");
            if (!found_upgrade) check_upgrade(towers_config, "towers");

            if (found_upgrade) {
                result.placement_cost += static_cast<int>(upgradeCost);
            } else {
                // Not a valid upgrade — charge full new cost
                const double cost =
                    getPlacementCost(towers_config, units_config, new_config);
                result.placement_cost += static_cast<int>(cost);
            }
        }
        // else: same config_id → no cost (move or unchanged)

        // Validate new position if moved (x or y changed)
        const double old_x = json_helpers::json_field_or_default<double>(old_it->second, "x", 0.0);
        const double old_y = json_helpers::json_field_or_default<double>(old_it->second, "y", 0.0);
        if (old_x != new_x || old_y != new_y) {
            auto vr = validateTDPlacement(
                new_x, new_y, new_config, map_metadata, new_placements, id,
                towers_config, units_config);
            if (!vr.valid) {
                result.error = "Invalid move for placement '" + id + "': " + vr.error;
            }
        }
    });

    // Process removals (in old set but not in new set)
    for (const auto& [id, p] : old_by_id) {
        if (seen.count(id)) continue;
        // Unit was removed — refund 80%
        const std::string config_id =
            json_helpers::json_string_or_empty(p, "config_id");
        const double cost =
            getPlacementCost(towers_config, units_config, config_id);
        result.refund += static_cast<int>(cost * 0.8);
    }

    result.new_gold = std::max(0, session_gold + gold_earned - result.placement_cost + result.refund);

    std::cerr << "[GoldCalculator] session_gold=" << session_gold
              << " gold_earned=" << gold_earned
              << " placement_cost=" << result.placement_cost
              << " refund=" << result.refund
              << " new_gold=" << result.new_gold
              << std::endl;

    return result;
}
