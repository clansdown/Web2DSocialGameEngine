#include "TDGoldCalculator.hpp"
#include "TDPlacementValidator.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "td_gold_calculator_test: FAIL: " << message << std::endl;
    ++failures;
}

nlohmann::json placement(
    const std::string& id,
    const std::string& config_id,
    int level = 0)
{
    return {
        {"id", id},
        {"config_id", config_id},
        {"x", 100.0},
        {"y", 100.0},
        {"level", level}
    };
}

nlohmann::json unit_config(
    const char* image,
    int exclusion_radius = 56)
{
    return {
        {"becomes", nullptr},
        {"cost", nlohmann::json::array({{{"gold", 80}}})},
        {"upgrade_cost", nlohmann::json::array({{{"gold", 60}}})},
        {"exclusion_radius", exclusion_radius},
        {"width", 50},
        {"height", 93},
        {"image_file", image}
    };
}

void test_becomes_null_does_not_throw() {
    const nlohmann::json old_placements = nlohmann::json::array({
        placement("p_1", "shortbow_archer")
    });
    const nlohmann::json new_placements = nlohmann::json::array({
        placement("p_1", "longbow_archer")
    });
    const nlohmann::json units = {
        {"units", {
            {"shortbow_archer", unit_config("shortbow_archer.png")},
            {"longbow_archer", unit_config("longbow_archer.png")}
        }}
    };
    const nlohmann::json towers = {{"towers", nlohmann::json::object()}};
    const nlohmann::json map = {
        {"paths", nlohmann::json::array()},
        {"exclusion_zones", nlohmann::json::array()}
    };

    const auto result = calculateGoldForRound(
        100, 0, old_placements, new_placements, towers, units, map);

    check(result.error.empty(), "becomes:null must not abort the gold calculation");
    check(result.placement_cost == 80, "becomes:null falls back to full new cost");
    check(result.new_gold == 20, "becomes:null keeps the expected gold");
}

void test_same_config_has_no_upgrade_cost() {
    const nlohmann::json placements = nlohmann::json::array({
        placement("p_1", "shortbow_archer")
    });
    const nlohmann::json units = {
        {"units", {
            {"shortbow_archer", unit_config("shortbow_archer.png")}
        }}
    };
    const nlohmann::json towers = {{"towers", nlohmann::json::object()}};
    const nlohmann::json map = {
        {"paths", nlohmann::json::array()},
        {"exclusion_zones", nlohmann::json::array()}
    };

    const auto result = calculateGoldForRound(
        100, 0, placements, placements, towers, units, map);

    check(result.error.empty(), "same config must not error");
    check(result.placement_cost == 0, "same config has no placement cost");
    check(result.new_gold == 100, "same config preserves gold");
}

void test_non_object_and_null_placements_are_skipped() {
    const nlohmann::json old_placements = nlohmann::json::array({
        nullptr,
        "not a placement",
        3,
        placement("p_1", "shortbow_archer")
    });
    const nlohmann::json new_placements = nlohmann::json::array({
        nullptr,
        "not a placement",
        placement("p_1", "shortbow_archer")
    });
    const nlohmann::json units = {
        {"units", {
            {"shortbow_archer", unit_config("shortbow_archer.png")}
        }}
    };
    const nlohmann::json towers = {{"towers", nlohmann::json::object()}};
    const nlohmann::json map = {
        {"paths", nlohmann::json::array()},
        {"exclusion_zones", nlohmann::json::array()}
    };

    const auto result = calculateGoldForRound(
        100, 0, old_placements, new_placements, towers, units, map);

    check(result.error.empty(), "non-object placement entries must be skipped");
    check(result.new_gold == 100, "non-object placement entries do not change gold");
}

} // namespace

int main() {
    test_becomes_null_does_not_throw();
    test_same_config_has_no_upgrade_cost();
    test_non_object_and_null_placements_are_skipped();

    if (failures != 0) {
        std::cerr << "td_gold_calculator_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }

    std::cout << "td_gold_calculator_test: PASS" << std::endl;
    return 0;
}
