#include "TDCompletionGold.hpp"

#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "td_completion_gold_test: FAIL: " << message << std::endl;
    ++failures;
}

}  // namespace

int main() {
    const nlohmann::json mobs = {
        {"dire_rat", {{"reward_gold", 2}}},
        {"matted_wolf", {{"reward_gold", 10}, {"spawn_on_death", {"dire_rat", "dire_rat"}}}},
        {"triboar", {{"reward_gold", 5}}}
    };

    const nlohmann::json empty = nlohmann::json::object();
    const nlohmann::json five_rats = nlohmann::json::array({
        {{"enemy_id", "dire_rat"}, {"count", 5}}
    });

    check(compute_td_gold_earned(five_rats, empty, empty, mobs, 1000) == 10,
          "all rats killed pays full bounty");

    check(compute_td_gold_earned(
              five_rats, {{"dire_rat", 2}}, empty, mobs, 1000) == 6,
          "leaked rats subtract from killed");

    check(compute_td_gold_earned(
              five_rats, empty, {{"dire_rat", 2}}, mobs, 1000) == 6,
          "despawned rats subtract from killed");

    check(compute_td_gold_earned(
              five_rats, {{"dire_rat", 2}}, {{"dire_rat", 2}}, mobs, 1000) == 2,
          "leaked and despawned combine");

    check(compute_td_gold_earned(
              five_rats, {{"dire_rat", 4}}, {{"dire_rat", 4}}, mobs, 1000) == 0,
          "over-subtraction clamps kills to zero");

    const nlohmann::json one_matted = nlohmann::json::array({
        {{"enemy_id", "matted_wolf"}, {"count", 1}}
    });
    check(compute_td_gold_earned(one_matted, empty, empty, mobs, 1000) == 14,
          "killed matted wolf pays itself plus death children");

    check(compute_td_gold_earned(
              one_matted, empty, {{"matted_wolf", 1}}, mobs, 1000) == 0,
          "despawned matted wolf pays nothing and spawns no death children");

    check(compute_td_gold_earned(
              five_rats, empty, empty, mobs, 7) == 7,
          "reward is capped at the wave limit");

    check(compute_td_gold_earned(
              five_rats, nlohmann::json::array(), {"dire_rat", 99}, mobs, 1000) == 10,
          "non-object count maps are ignored");

    const nlohmann::json bad_values = {
        {"dire_rat", {{"not", "an int"}}}
    };
    check(compute_td_gold_earned(
              five_rats, empty, bad_values, mobs, 1000) == 10,
          "non-integer despawned counts are ignored");

    if (failures > 0) {
        std::cerr << "td_completion_gold_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "td_completion_gold_test: ok" << std::endl;
    return 0;
}
