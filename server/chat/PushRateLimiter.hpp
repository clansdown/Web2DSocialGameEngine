#pragma once
// Per-endpoint-domain token buckets for Web Push subscription and delivery
// attempts. The limiter is intentionally per backend process: it is a safety
// valve, not a distributed quota. Standard push domains are exempted by the
// dispatcher before these buckets are consulted.
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>

namespace chat {

struct push_rate_limit_config {
    double subscription_global_refill_per_second = 0.2;
    double subscription_global_burst = 3.0;
    double subscription_account_refill_per_second = 0.2;
    double subscription_account_burst = 3.0;
    double delivery_overall_refill_per_second = 100.0;
    double delivery_overall_burst = 200.0;
    double delivery_global_refill_per_second = 20.0;
    double delivery_global_burst = 40.0;
    double delivery_account_refill_per_second = 2.0;
    double delivery_account_burst = 5.0;
    int retry_after_seconds = 30;
    int max_deferrals = 3;
    std::size_t map_capacity = 4096;
};

class push_rate_limiter {
public:
    push_rate_limiter();

    void configure(push_rate_limit_config config);

    // Returns true when both the global and per-account subscription buckets
    // allow one request. On denial, `retry_after_seconds` is at least 1.
    bool allow_subscription(int64_t account_id, const std::string& domain,
                            int64_t now_ms, int& retry_after_seconds);

    // Applies to every delivery, including standard domains. This is the
    // process-wide safety valve that prevents one event from saturating the
    // workers.
    bool allow_overall_delivery(int64_t now_ms, int& retry_after_seconds);

    // Same contract for delivery/test-push attempts.
    bool allow_delivery(int64_t account_id, const std::string& domain,
                        int64_t now_ms, int& retry_after_seconds);

    void prune(int64_t now_ms);

private:
    struct rate_bucket {
        double tokens = 0.0;
        int64_t last_refill_ms = 0;
        std::list<std::string>::iterator lru_position;
    };

    struct rate_bucket_table {
        std::unordered_map<std::string, rate_bucket> buckets;
        std::list<std::string> lru;
        double refill_per_second = 1.0;
        double burst = 1.0;
        std::size_t max_entries = 1;
    };

    bool allow_locked(rate_bucket_table& table, const std::string& key,
                      int64_t now_ms, int& retry_after_seconds, bool consume);
    void evict_lru_locked(rate_bucket_table& table);
    void configure_table(rate_bucket_table& table, double refill_per_second,
                         double burst, std::size_t max_entries);

    mutable std::mutex mutex_;
    push_rate_limit_config config_;
    rate_bucket_table subscription_global_;
    rate_bucket_table subscription_account_;
    rate_bucket_table delivery_overall_;
    rate_bucket_table delivery_global_;
    rate_bucket_table delivery_account_;
};

}  // namespace chat
