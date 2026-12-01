#include "chat/PushRateLimiter.hpp"

#include <algorithm>
#include <cmath>

namespace chat {

namespace {

int64_t max_i64(int64_t a, int64_t b) {
    return a > b ? a : b;
}

std::string account_domain_key(int64_t account_id, const std::string& domain) {
    return std::to_string(account_id) + "|" + domain;
}

}  // namespace

push_rate_limiter::push_rate_limiter() {
    configure(push_rate_limit_config{});
}

void push_rate_limiter::configure_table(rate_bucket_table& table,
                                        double refill_per_second, double burst,
                                        std::size_t max_entries) {
    table.refill_per_second = std::max(0.0001, refill_per_second);
    table.burst = std::max(1.0, burst);
    table.max_entries = std::max<std::size_t>(1, max_entries);
    table.buckets.clear();
    table.lru.clear();
}

void push_rate_limiter::configure(push_rate_limit_config config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = config;
    configure_table(subscription_global_, config.subscription_global_refill_per_second,
                    config.subscription_global_burst, config.map_capacity);
    configure_table(subscription_account_, config.subscription_account_refill_per_second,
                    config.subscription_account_burst, config.map_capacity);
    configure_table(delivery_overall_, config.delivery_overall_refill_per_second,
                    config.delivery_overall_burst, config.map_capacity);
    configure_table(delivery_global_, config.delivery_global_refill_per_second,
                    config.delivery_global_burst, config.map_capacity);
    configure_table(delivery_account_, config.delivery_account_refill_per_second,
                    config.delivery_account_burst, config.map_capacity);
}

void push_rate_limiter::evict_lru_locked(rate_bucket_table& table) {
    if (table.lru.empty()) return;
    const std::string key = table.lru.front();
    table.lru.pop_front();
    table.buckets.erase(key);
}

bool push_rate_limiter::allow_locked(rate_bucket_table& table, const std::string& key,
                                     int64_t now_ms, int& retry_after_seconds,
                                     bool consume) {
    auto found = table.buckets.find(key);
    if (found == table.buckets.end()) {
        if (table.buckets.size() >= table.max_entries) evict_lru_locked(table);
        rate_bucket bucket;
        bucket.tokens = table.burst;
        bucket.last_refill_ms = now_ms;
        bucket.lru_position = table.lru.insert(table.lru.end(), key);
        found = table.buckets.emplace(key, bucket).first;
    } else {
        rate_bucket& bucket = found->second;
        const int64_t elapsed_ms = max_i64(0, now_ms - bucket.last_refill_ms);
        if (elapsed_ms > 0) {
            bucket.tokens = std::min(
                table.burst,
                bucket.tokens + (static_cast<double>(elapsed_ms) / 1000.0) *
                                    table.refill_per_second);
            bucket.last_refill_ms = now_ms;
        }
        table.lru.erase(bucket.lru_position);
        bucket.lru_position = table.lru.insert(table.lru.end(), key);
    }

    rate_bucket& bucket = found->second;
    if (bucket.tokens >= 1.0) {
        if (consume) bucket.tokens -= 1.0;
        return true;
    }

    const double deficit = 1.0 - bucket.tokens;
    const int wait_seconds = std::max(
        1, static_cast<int>(std::ceil(deficit / table.refill_per_second)));
    retry_after_seconds = std::max(retry_after_seconds, wait_seconds);
    return false;
}

bool push_rate_limiter::allow_subscription(int64_t account_id, const std::string& domain,
                                           int64_t now_ms, int& retry_after_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    retry_after_seconds = std::max(retry_after_seconds, 1);
    const std::string account_key = account_domain_key(account_id, domain);

    const bool global_ok =
        allow_locked(subscription_global_, domain, now_ms, retry_after_seconds, false);
    const bool account_ok =
        allow_locked(subscription_account_, account_key, now_ms, retry_after_seconds, false);
    if (!global_ok || !account_ok) return false;

    allow_locked(subscription_global_, domain, now_ms, retry_after_seconds, true);
    allow_locked(subscription_account_, account_key, now_ms, retry_after_seconds, true);
    return true;
}

bool push_rate_limiter::allow_overall_delivery(int64_t now_ms,
                                                int& retry_after_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    retry_after_seconds = std::max(retry_after_seconds, 1);
    return allow_locked(delivery_overall_, "__all__", now_ms, retry_after_seconds,
                        true);
}

bool push_rate_limiter::allow_delivery(int64_t account_id, const std::string& domain,
                                       int64_t now_ms, int& retry_after_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    retry_after_seconds = std::max(retry_after_seconds, 1);
    const std::string account_key = account_domain_key(account_id, domain);

    const bool global_ok =
        allow_locked(delivery_global_, domain, now_ms, retry_after_seconds, false);
    const bool account_ok =
        allow_locked(delivery_account_, account_key, now_ms, retry_after_seconds, false);
    if (!global_ok || !account_ok) return false;

    allow_locked(delivery_global_, domain, now_ms, retry_after_seconds, true);
    allow_locked(delivery_account_, account_key, now_ms, retry_after_seconds, true);
    return true;
}

void push_rate_limiter::prune(int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t idle_limit_ms = 3600 * 1000;
    auto prune_table = [now_ms, idle_limit_ms](rate_bucket_table& table) {
        for (auto it = table.buckets.begin(); it != table.buckets.end();) {
            const rate_bucket& bucket = it->second;
            if (now_ms - bucket.last_refill_ms > idle_limit_ms &&
                bucket.tokens >= table.burst) {
                table.lru.erase(bucket.lru_position);
                it = table.buckets.erase(it);
            } else {
                ++it;
            }
        }
    };
    prune_table(subscription_global_);
    prune_table(subscription_account_);
    prune_table(delivery_overall_);
    prune_table(delivery_global_);
    prune_table(delivery_account_);
    (void)config_;
}

}  // namespace chat
