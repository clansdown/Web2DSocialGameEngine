#pragma once
#include <nlohmann/json.hpp>

/**
 * Computes the Tower Defense gold earned on a completed wave.
 *
 * The schedule seeds the number of spawned enemies per class. The client's
 * escaped map subtracts enemies that reached the exit, and the despawned map
 * subtracts enemies removed by the off-board / route-failure safety net (those
 * pay no bounty and spawn no death children). Killed enemies with a
 * `spawn_on_death` list add their children to the spawned counts, iterating
 * until no count changes. Counts are clamped to keep malformed configs from
 * overflowing, and the final reward sum is capped at the per-wave limit.
 */
int compute_td_gold_earned(const nlohmann::json& schedule,
                           const nlohmann::json& leaked,
                           const nlohmann::json& despawned,
                           const nlohmann::json& mobs,
                           int round_gold_limit);
