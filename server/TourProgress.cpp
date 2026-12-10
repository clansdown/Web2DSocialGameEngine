#include "TourProgress.hpp"

#include "JsonHelpers.hpp"

#include <algorithm>

nlohmann::json tour_progress_row::to_json() const {
    return {
        {"tour_id", tour_id},
        {"tour_version", tour_version},
        {"status", status},
        {"last_step_index", last_step_index},
        {"first_seen_at", first_seen_at},
        {"updated_at", updated_at}
    };
}

namespace tour_progress {

std::optional<nlohmann::json> find_tour_definition(
    const nlohmann::json& tours_config,
    const std::string& tour_id)
{
    for (const auto& entry : json_helpers::json_array_or_empty(tours_config, "tours")) {
        if (!entry.is_object()) continue;
        if (json_helpers::json_string_or_empty(entry, "id") == tour_id) {
            return entry;
        }
    }
    return std::nullopt;
}

int tour_definition_version(const nlohmann::json& definition) {
    return json_helpers::json_field_or_default<int>(definition, "version", 0);
}

int tour_step_count(const nlohmann::json& definition) {
    return static_cast<int>(
        json_helpers::json_array_or_empty(definition, "steps").size());
}

std::vector<tour_progress_row> list_tour_progress(
    sqlite::database& db,
    int64_t character_id)
{
    std::vector<tour_progress_row> rows;
    db << "SELECT character_id, tour_id, tour_version, status, last_step_index, "
          "first_seen_at, updated_at FROM character_tour_progress "
          "WHERE character_id = ? ORDER BY tour_id;"
       << character_id
       >> [&](int64_t cid, std::string tour_id, int version, std::string status,
              int last_step, int64_t first_seen, int64_t updated) {
              tour_progress_row row;
              row.character_id = cid;
              row.tour_id = std::move(tour_id);
              row.tour_version = version;
              row.status = std::move(status);
              row.last_step_index = last_step;
              row.first_seen_at = first_seen;
              row.updated_at = updated;
              rows.push_back(std::move(row));
          };
    return rows;
}

std::optional<tour_progress_row> upsert_tour_progress(
    sqlite::database& db,
    int64_t character_id,
    const std::string& tour_id,
    int tour_version,
    const std::string& status,
    int last_step_index,
    int64_t now)
{
    db << "INSERT INTO character_tour_progress "
          "(character_id, tour_id, tour_version, status, last_step_index, "
          "first_seen_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?) "
          "ON CONFLICT (character_id, tour_id) DO UPDATE SET "
          "tour_version = GREATEST(character_tour_progress.tour_version, "
          "                        EXCLUDED.tour_version), "
          "status = CASE "
          "  WHEN EXCLUDED.tour_version > character_tour_progress.tour_version "
          "    THEN EXCLUDED.status "
          "  WHEN EXCLUDED.tour_version = character_tour_progress.tour_version "
          "    AND (CASE EXCLUDED.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) > "
          "        (CASE character_tour_progress.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) "
          "    THEN EXCLUDED.status "
          "  ELSE character_tour_progress.status END, "
          "last_step_index = CASE "
          "  WHEN EXCLUDED.tour_version > character_tour_progress.tour_version "
          "    THEN EXCLUDED.last_step_index "
          "  WHEN EXCLUDED.tour_version = character_tour_progress.tour_version "
          "    AND (CASE EXCLUDED.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) >= "
          "        (CASE character_tour_progress.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) "
          "    THEN EXCLUDED.last_step_index "
          "  ELSE character_tour_progress.last_step_index END, "
          "updated_at = CASE "
          "  WHEN EXCLUDED.tour_version > character_tour_progress.tour_version "
          "    THEN EXCLUDED.updated_at "
          "  WHEN EXCLUDED.tour_version = character_tour_progress.tour_version "
          "    AND (CASE EXCLUDED.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) >= "
          "        (CASE character_tour_progress.status WHEN 'completed' THEN 2 "
          "         WHEN 'skipped' THEN 1 ELSE 0 END) "
          "    THEN EXCLUDED.updated_at "
          "  ELSE character_tour_progress.updated_at END;"
       << character_id << tour_id << tour_version << status << last_step_index
       << now << now;

    std::optional<tour_progress_row> row;
    db << "SELECT character_id, tour_id, tour_version, status, last_step_index, "
          "first_seen_at, updated_at FROM character_tour_progress "
          "WHERE character_id = ? AND tour_id = ?;"
       << character_id << tour_id
       >> [&](int64_t cid, std::string stored_tour_id, int version,
              std::string stored_status, int last_step, int64_t first_seen,
              int64_t updated) {
              tour_progress_row stored;
              stored.character_id = cid;
              stored.tour_id = std::move(stored_tour_id);
              stored.tour_version = version;
              stored.status = std::move(stored_status);
              stored.last_step_index = last_step;
              stored.first_seen_at = first_seen;
              stored.updated_at = updated;
              row = std::move(stored);
          };
    return row;
}

} // namespace tour_progress
