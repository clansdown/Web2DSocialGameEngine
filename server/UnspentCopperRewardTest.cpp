#include "UnspentCopperReward.hpp"

#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "unspent_copper_reward_test: FAIL: " << message << std::endl;
    ++failures;
}

}  // namespace

int main() {
    using namespace unspent_copper_reward;

    const nlohmann::json bonus = {
        {"1", 600},
        {"2", 400},
        {"3", 200}
    };

    check(resolve_rate(bonus, 1) == std::optional<int>(600), "difficulty 1 rate");
    check(resolve_rate(bonus, 2) == std::optional<int>(400), "difficulty 2 rate");
    check(resolve_rate(bonus, 3) == std::optional<int>(200), "difficulty 3 rate");
    check(!resolve_rate(bonus, 4).has_value(), "missing difficulty key is not permitted");
    check(!resolve_rate(bonus, 0).has_value(), "non-positive difficulty is not permitted");
    check(!resolve_rate(nlohmann::json::object(), 1).has_value(), "empty config is not permitted");
    check(!resolve_rate(nlohmann::json::array(), 1).has_value(), "non-object config is ignored");
    check(!resolve_rate({{"1", 0}}, 1).has_value(), "zero rate is invalid");
    check(!resolve_rate({{"1", -5}}, 1).has_value(), "negative rate is invalid");
    check(!resolve_rate({{"1", "600"}}, 1).has_value(), "non-integer rate is invalid");
    check(!resolve_rate({{"1", true}}, 1).has_value(), "boolean rate is invalid");

    check(compute_raw_bonus_pence(1450, 400) == 3, "floor division keeps integer pennies");
    check(compute_raw_bonus_pence(1200, 600) == 2, "exact multiple");
    check(compute_raw_bonus_pence(599, 600) == 0, "below rate yields zero");
    check(compute_raw_bonus_pence(0, 600) == 0, "zero copper yields zero");
    check(compute_raw_bonus_pence(-50, 600) == 0, "negative copper clamps to zero");
    check(compute_raw_bonus_pence(700, 0) == 0, "zero rate clamps to zero");

    check(apply_pool_multiplier(3, 1.0) == 3, "full pool multiplier");
    check(apply_pool_multiplier(3, 0.5) == 1, "half pool multiplier floors");
    check(apply_pool_multiplier(3, 0.25) == 0, "quarter pool multiplier floors");
    check(apply_pool_multiplier(8, 0.25) == 2, "quarter pool exact multiple");
    check(apply_pool_multiplier(0, 0.5) == 0, "zero raw bonus stays zero");
    check(apply_pool_multiplier(3, 0.0) == 0, "zero multiplier yields zero");

    const nlohmann::json campaign = build_breakdown(1450, 400, 3, 3, std::nullopt);
    check(campaign.value("unspent_copper", -1) == 1450, "breakdown unspent copper");
    check(campaign.value("copper_per_penny", -1) == 400, "breakdown rate");
    check(campaign.value("base_bonus_pence", -1) == 3, "breakdown base bonus");
    check(campaign.value("bonus_pence", -1) == 3, "breakdown awarded bonus");
    check(!campaign.contains("pool_multiplier"), "campaign breakdown omits pool multiplier");

    const nlohmann::json ongoing = build_breakdown(1450, 400, 3, 1, 0.5);
    check(ongoing.value("bonus_pence", -1) == 1, "ongoing breakdown uses awarded bonus");
    check(ongoing.contains("pool_multiplier"), "ongoing breakdown includes pool multiplier");
    check(ongoing.value("pool_multiplier", 0.0) == 0.5, "pool multiplier value");

    if (failures > 0) {
        std::cerr << "unspent_copper_reward_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "unspent_copper_reward_test: ok" << std::endl;
    return 0;
}
