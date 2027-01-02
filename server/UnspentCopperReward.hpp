#pragma once
#include <nlohmann/json.hpp>
#include <optional>

/**
 * Pure helpers for the Tower Defense unspent-copper bonus.
 *
 * Config entries carry an optional `unspent_copper_bonus` object mapping a
 * numeric difficulty (as a canonical string, e.g. "1") to a positive integer
 * "copper per penny" rate. The bonus conversion is floor(unspent_copper / rate)
 * pennies; ongoing rewards additionally scale the bonus by the reward-pool
 * multiplier already applied to the base reward.
 */
namespace unspent_copper_reward {

/**
 * Resolves the configured copper-per-penny rate for a difficulty.
 *
 * @param bonus_config - Optional `unspent_copper_bonus` JSON value.
 * @param difficulty - Session difficulty (positive integer).
 * @returns Rate when the config is an object with a positive integer entry for
 *   the canonical string key of `difficulty`; std::nullopt otherwise.
 */
std::optional<int> resolve_rate(const nlohmann::json& bonus_config, int difficulty);

/**
 * Computes raw bonus pence before any reward-pool multiplier.
 *
 * @param unspent_copper - Final unspent copper (server-authoritative new_gold).
 * @param copper_per_penny - Positive configured conversion rate.
 * @returns floor(unspent_copper / copper_per_penny), clamped at zero.
 */
int compute_raw_bonus_pence(int unspent_copper, int copper_per_penny);

/**
 * Applies the ongoing reward-pool multiplier to a raw bonus amount.
 *
 * @param raw_bonus_pence - Bonus before the pool multiplier.
 * @param pool_multiplier - Reward-pool multiplier (1.0, 0.5, 0.25, ...).
 * @returns floor(raw_bonus_pence * pool_multiplier), clamped at zero.
 */
int apply_pool_multiplier(int raw_bonus_pence, double pool_multiplier);

/**
 * Builds the optional response breakdown object for a permitted bonus.
 *
 * @param unspent_copper - Final unspent copper.
 * @param copper_per_penny - Rate used for the conversion.
 * @param base_bonus_pence - Raw conversion before pool scaling.
 * @param bonus_pence - Actual bonus awarded/eligible after modifiers.
 * @param pool_multiplier - Applied ongoing pool multiplier, if any.
 * @returns JSON object with the breakdown fields.
 */
nlohmann::json build_breakdown(
    int unspent_copper,
    int copper_per_penny,
    int base_bonus_pence,
    int bonus_pence,
    std::optional<double> pool_multiplier);

}  // namespace unspent_copper_reward
