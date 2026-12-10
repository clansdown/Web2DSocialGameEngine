#pragma once

#include <nlohmann/json.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "db/postgres_sqlite_compat.hpp"

struct tour_progress_row {
    int64_t character_id = 0;
    std::string tour_id;
    int tour_version = 0;
    std::string status;
    int last_step_index = 0;
    int64_t first_seen_at = 0;
    int64_t updated_at = 0;

    nlohmann::json to_json() const;
};

namespace tour_progress {

/**
 * Finds one tour definition in the catalog.
 *
 * @param tours_config - Parsed game/config/tours.json
 * @param tour_id - Catalog tour ID
 * @returns The tour definition object, or nullopt
 */
std::optional<nlohmann::json> find_tour_definition(
    const nlohmann::json& tours_config,
    const std::string& tour_id);

/**
 * Returns a tour definition's current version, or 0 when unavailable.
 *
 * @param definition - One tour definition object
 * @returns Positive version, or 0
 */
int tour_definition_version(const nlohmann::json& definition);

/**
 * Returns the number of authored steps in a tour definition.
 *
 * @param definition - One tour definition object
 * @returns Step count, or 0
 */
int tour_step_count(const nlohmann::json& definition);

/**
 * Lists one character's tour progress rows.
 *
 * @param db - Game database handle
 * @param character_id - Character whose progress is read
 * @returns Rows ordered by tour ID
 */
std::vector<tour_progress_row> list_tour_progress(
    sqlite::database& db,
    int64_t character_id);

/**
 * Inserts or merges one tour-progress update.
 *
 * Version is monotonic. For the same version, status precedence is
 * started < skipped < completed, so a replay cannot downgrade a terminal row.
 * first_seen_at is retained from the first insert.
 *
 * @param db - Game database handle
 * @param character_id - Character whose progress is updated
 * @param tour_id - Catalog tour ID
 * @param tour_version - Version reported by the client
 * @param status - started | skipped | completed
 * @param last_step_index - Last authored step index
 * @param now - Current Unix timestamp
 * @returns The stored row, or nullopt when the row could not be read back
 */
std::optional<tour_progress_row> upsert_tour_progress(
    sqlite::database& db,
    int64_t character_id,
    const std::string& tour_id,
    int tour_version,
    const std::string& status,
    int last_step_index,
    int64_t now);

} // namespace tour_progress
