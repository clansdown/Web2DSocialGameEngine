#include "UnspentCopperReward.hpp"

#include <cmath>
#include <string>

namespace unspent_copper_reward {

std::optional<int> resolve_rate(const nlohmann::json& bonus_config, int difficulty) {
    if (!bonus_config.is_object() || difficulty < 1) return std::nullopt;
    const std::string key = std::to_string(difficulty);
    if (!bonus_config.contains(key)) return std::nullopt;
    const auto& value = bonus_config[key];
    if (!value.is_number_integer()) return std::nullopt;
    const int rate = value.get<int>();
    if (rate <= 0) return std::nullopt;
    return rate;
}

int compute_raw_bonus_pence(int unspent_copper, int copper_per_penny) {
    if (unspent_copper <= 0 || copper_per_penny <= 0) return 0;
    return unspent_copper / copper_per_penny;
}

int apply_pool_multiplier(int raw_bonus_pence, double pool_multiplier) {
    if (raw_bonus_pence <= 0) return 0;
    if (!std::isfinite(pool_multiplier) || pool_multiplier <= 0.0) return 0;
    const double scaled = std::floor(static_cast<double>(raw_bonus_pence) * pool_multiplier);
    if (scaled <= 0.0) return 0;
    return static_cast<int>(scaled);
}

nlohmann::json build_breakdown(
    int unspent_copper,
    int copper_per_penny,
    int base_bonus_pence,
    int bonus_pence,
    std::optional<double> pool_multiplier) {
    nlohmann::json breakdown = nlohmann::json::object();
    breakdown["unspent_copper"] = unspent_copper;
    breakdown["copper_per_penny"] = copper_per_penny;
    breakdown["base_bonus_pence"] = base_bonus_pence;
    breakdown["bonus_pence"] = bonus_pence;
    if (pool_multiplier.has_value()) {
        breakdown["pool_multiplier"] = *pool_multiplier;
    }
    return breakdown;
}

}  // namespace unspent_copper_reward
