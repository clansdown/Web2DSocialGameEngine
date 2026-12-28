#include "UnitUnlockCalculator.hpp"
#include "GameConfigCache.hpp"
#include "JsonHelpers.hpp"
#include <algorithm>
#include <iostream>
#include <set>
#include <vector>

void UnitUnlockCalculator::grant_starting_unlocks(
    const config_snapshot& config_cache,
    sqlite::database& db,
    int character_id,
    int64_t timestamp)
{
    // Check if character already has any unlocks
    int existing = 0;
    db << "SELECT COUNT(*) FROM td_player_unlocks WHERE character_id = ?;"
       << character_id
       >> [&](int count) { existing = count; };

    if (existing > 0) {
        return; // Already granted
    }

    const auto& unlocks_config = config_cache.getTowerDefenseUnitUnlocks();

    if (!unlocks_config.contains("starting")) {
        return;
    }

    const auto& starting = unlocks_config["starting"];

    for (const auto& unit_id : json_helpers::json_array_or_empty(starting, "units")) {
        if (!unit_id.is_string()) continue;
        db << "INSERT OR IGNORE INTO td_player_unlocks "
              "(character_id, item_type, item_id, unlocked_at) "
              "VALUES (?, 'unit', ?, ?);"
           << character_id << unit_id.get<std::string>() << timestamp;
    }

    for (const auto& tower_id : json_helpers::json_array_or_empty(starting, "towers")) {
        if (!tower_id.is_string()) continue;
        db << "INSERT OR IGNORE INTO td_player_unlocks "
              "(character_id, item_type, item_id, unlocked_at) "
              "VALUES (?, 'tower', ?, ?);"
           << character_id << tower_id.get<std::string>() << timestamp;
    }
}

nlohmann::json UnitUnlockCalculator::get_player_unlocks(
    sqlite::database& db,
    int character_id)
{
    nlohmann::json result;
    result["units"] = nlohmann::json::array();
    result["towers"] = nlohmann::json::array();

    db << "SELECT item_type, item_id FROM td_player_unlocks "
          "WHERE character_id = ? ORDER BY item_type, item_id;"
       << character_id
       >> [&](std::string item_type, std::string item_id) {
            if (item_type == "unit") {
                result["units"].push_back(item_id);
            } else if (item_type == "tower") {
                result["towers"].push_back(item_id);
            }
        };

    return result;
}

nlohmann::json UnitUnlockCalculator::get_piece_order(
    const config_snapshot& config_cache)
{
    nlohmann::json order = nlohmann::json::array();
    const auto unlocks_config = config_cache.getTowerDefenseUnitUnlocks();
    if (!unlocks_config.is_object()) {
        return order;
    }

    std::set<std::string> seen;
    auto append_id = [&](const nlohmann::json& id_value) {
        if (!id_value.is_string()) return;
        const std::string id = id_value.get<std::string>();
        if (id.empty() || !seen.insert(id).second) return;
        order.push_back(id);
    };
    auto append_list = [&](const nlohmann::json& object, const char* key) {
        for (const auto& id_value : json_helpers::json_array_or_empty(object, key)) {
            append_id(id_value);
        }
    };

    if (unlocks_config.contains("starting") && unlocks_config["starting"].is_object()) {
        const nlohmann::json starting = unlocks_config["starting"];
        append_list(starting, "units");
        append_list(starting, "towers");
    }

    struct milestone_entry {
        int count;
        std::size_t index;
        const nlohmann::json* milestone;
    };
    std::vector<milestone_entry> milestones;
    const nlohmann::json raw_milestones =
        json_helpers::json_array_or_empty(unlocks_config, "milestones");
    for (std::size_t i = 0; i < raw_milestones.size(); ++i) {
        const nlohmann::json& milestone = raw_milestones[i];
        if (!milestone.is_object()) continue;
        const nlohmann::json condition =
            json_helpers::json_object_or_empty(milestone, "condition");
        const int count =
            json_helpers::json_field_or_default<int>(condition, "count", 0);
        milestones.push_back({count, i, &milestone});
    }
    std::stable_sort(
        milestones.begin(), milestones.end(),
        [](const milestone_entry& a, const milestone_entry& b) {
            if (a.count != b.count) return a.count < b.count;
            return a.index < b.index;
        });
    for (const auto& entry : milestones) {
        const nlohmann::json reward =
            json_helpers::json_object_or_empty(*entry.milestone, "reward");
        append_list(reward, "units");
        append_list(reward, "towers");
    }
    return order;
}

nlohmann::json UnitUnlockCalculator::check_and_grant_milestones(
    const config_snapshot& config_cache,
    sqlite::database& db,
    int character_id,
    int completed_count,
    int64_t timestamp)
{
    nlohmann::json new_unlocks;
    new_unlocks["new_units"] = nlohmann::json::array();
    new_unlocks["new_towers"] = nlohmann::json::array();

    const auto& unlocks_config = config_cache.getTowerDefenseUnitUnlocks();

    if (!unlocks_config.contains("milestones")) {
        return new_unlocks;
    }

    for (const auto& milestone : json_helpers::json_array_or_empty(unlocks_config, "milestones")) {
        if (!milestone.is_object()) continue;

        const auto condition = json_helpers::json_object_or_empty(milestone, "condition");
        const std::string condition_type =
            json_helpers::json_string_or_empty(condition, "type");

        bool met = false;

        if (condition_type == "levels_completed") {
            const int required =
                json_helpers::json_field_or_default<int>(condition, "count", 0);
            met = (completed_count >= required);
        }

        if (!met) continue;

        // Check if reward items are already unlocked
        std::vector<std::string> to_unlock_units;
        std::vector<std::string> to_unlock_towers;

        auto check_item = [&](const std::string& item_type, const std::string& item_id) {
            int exists = 0;
            db << "SELECT COUNT(*) FROM td_player_unlocks "
                  "WHERE character_id = ? AND item_type = ? AND item_id = ?;"
               << character_id << item_type << item_id
               >> [&](int count) { exists = count; };

            if (exists == 0) {
                if (item_type == "unit") to_unlock_units.push_back(item_id);
                else if (item_type == "tower") to_unlock_towers.push_back(item_id);
            }
        };

        const auto reward = json_helpers::json_object_or_empty(milestone, "reward");
        for (const auto& unit_id : json_helpers::json_array_or_empty(reward, "units")) {
            if (!unit_id.is_string()) continue;
            check_item("unit", unit_id.get<std::string>());
        }

        for (const auto& tower_id : json_helpers::json_array_or_empty(reward, "towers")) {
            if (!tower_id.is_string()) continue;
            check_item("tower", tower_id.get<std::string>());
        }

        // Grant any newly discovered items
        for (const auto& unit_id : to_unlock_units) {
            db << "INSERT OR IGNORE INTO td_player_unlocks "
                  "(character_id, item_type, item_id, unlocked_at) "
                  "VALUES (?, 'unit', ?, ?);"
               << character_id << unit_id << timestamp;

            nlohmann::json item;
            item["id"] = unit_id;
            item["text_key"] = "ui_unit_" + unit_id;
            new_unlocks["new_units"].push_back(item);
        }

        for (const auto& tower_id : to_unlock_towers) {
            db << "INSERT OR IGNORE INTO td_player_unlocks "
                  "(character_id, item_type, item_id, unlocked_at) "
                  "VALUES (?, 'tower', ?, ?);"
               << character_id << tower_id << timestamp;

            nlohmann::json titem;
            titem["id"] = tower_id;
            titem["text_key"] = "ui_tower_" + tower_id;
            new_unlocks["new_towers"].push_back(titem);
        }
    }

    return new_unlocks;
}
