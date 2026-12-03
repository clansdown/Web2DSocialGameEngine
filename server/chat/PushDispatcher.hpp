#pragma once
// Bounded asynchronous Web Push delivery pipeline. Chat handlers enqueue
// immutable events; workers resolve recipients, enforce endpoint policy and
// domain rate limits, send through PushSender, and own retry/outcome state.
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "chat/PushEndpointPolicy.hpp"
#include "chat/PushRateLimiter.hpp"
#include "chat/PushTypes.hpp"

namespace chat {

struct push_delivery_config {
    std::size_t queue_capacity = 1024;
    std::size_t worker_count = 2;
    double coalesce_high_water = 0.80;
    int64_t max_event_age_seconds = 300;
    int max_attempts = 25;
    int64_t max_delivery_age_seconds = 86400;
    std::vector<int> backoff_seconds{60, 3600};
    int request_timeout_ms = 5000;
    int64_t prune_after_seconds = 604800;
    int64_t prune_min_failures = 12;
    int64_t tombstone_retention_seconds = 7776000;
    int64_t domain_health_window_seconds = 86400;
    int64_t domain_health_min_samples = 20;
    double domain_health_max_failure_rate = 0.50;
    int64_t prune_check_interval_seconds = 3600;
    std::size_t max_deliveries_per_event = 512;
    std::size_t max_subscriptions_per_account = 20;
    std::size_t endpoint_max_length = 4096;
    std::vector<std::string> standard_push_domains;
    bool allow_insecure_test_endpoints = false;
    push_rate_limit_config rate_limit;
};

class PushDispatcher {
public:
    static PushDispatcher& instance();

    // Parses the optional `delivery` block from push.json. Safe before start()
    // and from the config-reload callback.
    void configure(const nlohmann::json& push_config);

    // Starts workers. Must be called after curl_global_init().
    void start();

    // Drops pending work, wakes workers, and joins them. Idempotent.
    void shutdown();

    bool enqueue_chat_event(chat_push_event event);
    bool enqueue_test_event(test_push_event event);
    bool enqueue_account_event(account_push_event event);

    std::optional<push_endpoint_info> validate_endpoint(
        const std::string& endpoint, push_endpoint_error& error) const;

    bool allow_subscription(int64_t account_id, const push_endpoint_info& endpoint,
                            int& retry_after_seconds);
    bool allow_delivery(int64_t account_id, const push_endpoint_info& endpoint,
                        int& retry_after_seconds);

    push_delivery_stats stats() const;
    std::size_t pending() const;
    std::size_t max_subscriptions_per_account() const;

private:
    PushDispatcher() = default;
    ~PushDispatcher();

    PushDispatcher(const PushDispatcher&) = delete;
    PushDispatcher& operator=(const PushDispatcher&) = delete;

    struct counters {
        std::atomic<uint64_t> events_enqueued{0};
        std::atomic<uint64_t> events_coalesced{0};
        std::atomic<uint64_t> events_dropped_full{0};
        std::atomic<uint64_t> events_dropped_stale{0};
        std::atomic<uint64_t> deliveries_started{0};
        std::atomic<uint64_t> deliveries_ok{0};
        std::atomic<uint64_t> deliveries_retryable{0};
        std::atomic<uint64_t> deliveries_gone{0};
        std::atomic<uint64_t> deliveries_exhausted{0};
        std::atomic<uint64_t> deliveries_rate_limited{0};
        std::atomic<uint64_t> deliveries_policy_rejected{0};
        std::atomic<uint64_t> deliveries_dropped_event_cap{0};
        std::atomic<uint64_t> deliveries_dropped_stale{0};
        std::atomic<uint64_t> deliveries_key_missing{0};
        std::atomic<uint64_t> subscriptions_tombstoned{0};
        std::atomic<uint64_t> recipients_collapsed{0};
        std::atomic<uint64_t> test_pings_enqueued{0};
        std::atomic<uint64_t> test_pings_delivered{0};
        std::atomic<uint64_t> account_notifications_enqueued{0};
        std::atomic<uint64_t> account_notifications_delivered{0};
        std::atomic<uint64_t> worker_errors{0};
    };

    bool enqueue_event_locked(push_event event, int64_t now_ms);
    bool coalesce_locked(const std::string& chat_id);
    void prune_stale_locked(int64_t now_ms);
    void enqueue_delivery(push_delivery delivery);
    void worker_loop();
    void process_event(const push_event& event);
    void process_delivery(push_delivery delivery);
    void schedule_retry(push_delivery delivery, int64_t not_before_ms);
    int64_t next_wake_ms_locked(int64_t now_ms) const;
    push_delivery_config config_snapshot() const;
    void mark_subscription_success(const std::string& id);
    void increment_subscription_failure(const std::string& id,
                                        const std::string& reason,
                                        long http_status);
    void tombstone_subscription(const std::string& id, const std::string& reason);
    void delete_subscription(const std::string& id);
    void record_delivery_observation(const std::string& host,
                                     const std::string& outcome,
                                     long http_status, int64_t elapsed_ms);
    void maybe_prune_subscriptions(int64_t now_ms);
    bool domain_is_healthy(const std::string& host, int64_t now_seconds);
    void purge_tombstoned_subscriptions(int64_t now_seconds);

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::list<push_event> event_queue_;
    std::deque<push_delivery> delivery_queue_;
    std::multimap<int64_t, push_delivery> retry_queue_;
    std::vector<std::thread> workers_;
    bool started_ = false;
    bool stopping_ = false;
    push_delivery_config config_;
    push_endpoint_policy endpoint_policy_;
    push_rate_limiter rate_limiter_;
    std::atomic<int64_t> last_prune_check_ms_{0};
    counters counters_;
};

}  // namespace chat
