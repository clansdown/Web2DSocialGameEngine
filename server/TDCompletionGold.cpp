#include "TDCompletionGold.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int read_enemy_count(const nlohmann::json& counts, const std::string& enemy_id) {
    if (!counts.is_object() || !counts.contains(enemy_id)) return 0;
    const auto& value = counts[enemy_id];
    if (!value.is_number_integer()) return 0;
    return std::max(0, value.get<int>());
}

}  // namespace

int compute_td_gold_earned(const nlohmann::json& schedule,
                           const nlohmann::json& leaked,
                           const nlohmann::json& despawned,
                           const nlohmann::json& mobs,
                           int round_gold_limit) {
    if (round_gold_limit <= 0) return 0;

    constexpr int kMaxTdEnemies = 1000000;
    constexpr int kMaxTdSpawnPasses = 16;

    std::unordered_map<std::string, int> spawned;
    if (schedule.is_array()) {
        for (const auto& entry : schedule) {
            if (!entry.is_object()) continue;
            if (!entry.contains("enemy_id") || !entry["enemy_id"].is_string()) {
                continue;
            }
            const std::string enemy_id = entry["enemy_id"].get<std::string>();
            if (enemy_id.empty()) continue;
            int count = 0;
            if (entry.contains("count") && entry["count"].is_number_integer()) {
                count = std::max(0, entry["count"].get<int>());
            }
            if (count <= 0) continue;
            int& total = spawned[enemy_id];
            total = std::min(kMaxTdEnemies, total + count);
        }
    }

    std::unordered_map<std::string, int> killed_previous;
    for (int pass = 0; pass < kMaxTdSpawnPasses; ++pass) {
        bool changed = false;
        std::vector<std::string> ids;
        ids.reserve(spawned.size());
        for (const auto& [enemy_id, count] : spawned) {
            (void)count;
            ids.push_back(enemy_id);
        }

        for (const auto& enemy_id : ids) {
            const auto spawned_it = spawned.find(enemy_id);
            if (spawned_it == spawned.end()) continue;
            const int spawned_count = spawned_it->second;

            const int leaked_count = read_enemy_count(leaked, enemy_id);
            const int despawned_count = read_enemy_count(despawned, enemy_id);
            const long long remaining_killed =
                static_cast<long long>(spawned_count) - leaked_count - despawned_count;
            const int killed = static_cast<int>(
                std::clamp<long long>(remaining_killed, 0, kMaxTdEnemies));
            const int previous = killed_previous[enemy_id];
            if (killed <= previous) continue;

            const int delta = killed - previous;
            killed_previous[enemy_id] = killed;
            changed = true;

            if (!mobs.is_object() || !mobs.contains(enemy_id) ||
                !mobs[enemy_id].is_object()) {
                continue;
            }
            const auto& mob = mobs[enemy_id];
            if (!mob.contains("spawn_on_death") ||
                !mob["spawn_on_death"].is_array()) {
                continue;
            }
            for (const auto& child : mob["spawn_on_death"]) {
                if (!child.is_string()) continue;
                const std::string child_id = child.get<std::string>();
                if (child_id.empty()) continue;
                int& child_total = spawned[child_id];
                const long long next_total =
                    static_cast<long long>(child_total) + delta;
                child_total = static_cast<int>(
                    std::min<long long>(kMaxTdEnemies, next_total));
            }
        }

        if (!changed) break;
    }

    long long total_reward = 0;
    for (const auto& [enemy_id, killed] : killed_previous) {
        if (killed <= 0) continue;
        if (!mobs.is_object() || !mobs.contains(enemy_id) ||
            !mobs[enemy_id].is_object()) {
            continue;
        }
        const auto& mob = mobs[enemy_id];
        int reward = 0;
        if (mob.contains("reward_gold") && mob["reward_gold"].is_number_integer()) {
            reward = std::max(0, mob["reward_gold"].get<int>());
        }
        total_reward += static_cast<long long>(killed) * reward;
        if (total_reward >= round_gold_limit) return round_gold_limit;
    }

    return static_cast<int>(std::min<long long>(total_reward, round_gold_limit));
}
