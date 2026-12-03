#include "chat/PushDispatcher.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <utility>

#include "chat/ChatDB.hpp"
#include "chat/ChatService.hpp"
#include "chat/PushSender.hpp"

namespace chat {

namespace {

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void push_log(const std::string& level, const std::string& message) {
    static std::mutex log_mutex;
    std::lock_guard<std::mutex> lock(log_mutex);
    std::ostream& stream = (level == "error") ? std::cerr : std::cout;
    stream << "[PushDispatcher] " << message << std::endl;
}

std::size_t read_size(const nlohmann::json& object, const char* key,
                      std::size_t fallback, std::size_t minimum, std::size_t maximum) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_number_integer()) {
        return fallback;
    }
    const int64_t value = object[key].get<int64_t>();
    if (value < 0) return fallback;
    return static_cast<std::size_t>(std::clamp<int64_t>(
        value, static_cast<int64_t>(minimum), static_cast<int64_t>(maximum)));
}

int read_int(const nlohmann::json& object, const char* key, int fallback,
             int minimum, int maximum) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_number_integer()) {
        return fallback;
    }
    return std::clamp(object[key].get<int>(), minimum, maximum);
}

int64_t read_i64(const nlohmann::json& object, const char* key, int64_t fallback,
                 int64_t minimum, int64_t maximum) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_number_integer()) {
        return fallback;
    }
    return std::clamp(object[key].get<int64_t>(), minimum, maximum);
}

double read_double(const nlohmann::json& object, const char* key, double fallback,
                   double minimum, double maximum) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_number()) {
        return fallback;
    }
    return std::clamp(object[key].get<double>(), minimum, maximum);
}

bool read_bool(const nlohmann::json& object, const char* key, bool fallback) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_boolean()) {
        return fallback;
    }
    return object[key].get<bool>();
}

std::vector<int> read_backoff(const nlohmann::json& object, const char* key,
                              const std::vector<int>& fallback) {
    if (!object.is_object() || !object.contains(key) ||
        !object[key].is_array()) {
        return fallback;
    }
    std::vector<int> values;
    for (const auto& value : object[key]) {
        if (!value.is_number_integer()) continue;
        values.push_back(std::max(0, value.get<int>()));
    }
    if (values.empty()) return fallback;
    return values;
}

std::vector<std::string> read_standard_domains(const nlohmann::json& object) {
    std::vector<std::string> domains = default_standard_push_domains();
    if (!object.is_object() || !object.contains("standard_push_domains") ||
        !object["standard_push_domains"].is_array()) {
        return domains;
    }
    for (const auto& entry : object["standard_push_domains"]) {
        if (!entry.is_string()) continue;
        std::string domain = entry.get<std::string>();
        std::transform(domain.begin(), domain.end(), domain.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        while (!domain.empty() && domain.back() == '.') domain.pop_back();
        if (!domain.empty()) domains.push_back(std::move(domain));
    }
    std::sort(domains.begin(), domains.end());
    domains.erase(std::unique(domains.begin(), domains.end()), domains.end());
    return domains;
}

push_rate_limit_config parse_rate_limit_config(const nlohmann::json& delivery) {
    push_rate_limit_config config;
    if (!delivery.is_object() || !delivery.contains("rate_limit") ||
        !delivery["rate_limit"].is_object()) {
        return config;
    }
    const auto& rate = delivery["rate_limit"];
    config.subscription_global_refill_per_second =
        read_double(rate, "subscription_global_refill_per_second",
                    config.subscription_global_refill_per_second, 0.0001, 100000.0);
    config.subscription_global_burst =
        read_double(rate, "subscription_global_burst",
                    config.subscription_global_burst, 1.0, 100000.0);
    config.subscription_account_refill_per_second =
        read_double(rate, "subscription_account_refill_per_second",
                    config.subscription_account_refill_per_second, 0.0001, 100000.0);
    config.subscription_account_burst =
        read_double(rate, "subscription_account_burst",
                    config.subscription_account_burst, 1.0, 100000.0);
    config.delivery_overall_refill_per_second =
        read_double(rate, "delivery_overall_refill_per_second",
                    config.delivery_overall_refill_per_second, 0.0001, 100000.0);
    config.delivery_overall_burst =
        read_double(rate, "delivery_overall_burst",
                    config.delivery_overall_burst, 1.0, 100000.0);
    config.delivery_global_refill_per_second =
        read_double(rate, "delivery_global_refill_per_second",
                    config.delivery_global_refill_per_second, 0.0001, 100000.0);
    config.delivery_global_burst =
        read_double(rate, "delivery_global_burst",
                    config.delivery_global_burst, 1.0, 100000.0);
    config.delivery_account_refill_per_second =
        read_double(rate, "delivery_account_refill_per_second",
                    config.delivery_account_refill_per_second, 0.0001, 100000.0);
    config.delivery_account_burst =
        read_double(rate, "delivery_account_burst",
                    config.delivery_account_burst, 1.0, 100000.0);
    config.retry_after_seconds =
        read_int(rate, "retry_after_seconds", config.retry_after_seconds, 1, 86400);
    config.max_deferrals =
        read_int(rate, "max_deferrals", config.max_deferrals, 0, 1000);
    config.map_capacity =
        read_size(rate, "map_capacity", config.map_capacity, 1, 1000000);
    return config;
}

push_delivery_config parse_push_delivery_config(const nlohmann::json& push_config) {
    push_delivery_config config;
    if (!push_config.is_object() || !push_config.contains("delivery") ||
        !push_config["delivery"].is_object()) {
        config.standard_push_domains = default_standard_push_domains();
        return config;
    }

    const auto& delivery = push_config["delivery"];
    config.queue_capacity =
        read_size(delivery, "queue_capacity", config.queue_capacity, 1, 1000000);
    config.worker_count =
        read_size(delivery, "worker_count", config.worker_count, 1, 32);
    config.coalesce_high_water =
        read_double(delivery, "coalesce_high_water", config.coalesce_high_water, 0.0, 1.0);
    config.max_event_age_seconds =
        read_i64(delivery, "max_event_age_seconds", config.max_event_age_seconds, 1,
                 604800);
    config.max_attempts =
        read_int(delivery, "max_attempts", config.max_attempts, 1, 1000);
    config.max_delivery_age_seconds =
        read_i64(delivery, "max_delivery_age_seconds",
                 config.max_delivery_age_seconds, 60, 604800);
    config.backoff_seconds =
        read_backoff(delivery, "backoff_seconds", config.backoff_seconds);
    config.prune_after_seconds =
        read_i64(delivery, "prune_after_seconds", config.prune_after_seconds,
                 3600, 31536000);
    config.prune_min_failures =
        read_i64(delivery, "prune_min_failures", config.prune_min_failures, 1,
                 1000000);
    config.tombstone_retention_seconds =
        read_i64(delivery, "tombstone_retention_seconds",
                 config.tombstone_retention_seconds, 3600, 31536000);
    config.domain_health_window_seconds =
        read_i64(delivery, "domain_health_window_seconds",
                 config.domain_health_window_seconds, 60, 2592000);
    config.domain_health_min_samples =
        read_i64(delivery, "domain_health_min_samples",
                 config.domain_health_min_samples, 1, 1000000);
    config.domain_health_max_failure_rate =
        read_double(delivery, "domain_health_max_failure_rate",
                    config.domain_health_max_failure_rate, 0.0, 1.0);
    config.prune_check_interval_seconds =
        read_i64(delivery, "prune_check_interval_seconds",
                 config.prune_check_interval_seconds, 60, 86400);
    config.request_timeout_ms =
        read_int(delivery, "request_timeout_ms", config.request_timeout_ms, 100, 60000);
    config.max_deliveries_per_event =
        read_size(delivery, "max_deliveries_per_event",
                  config.max_deliveries_per_event, 1, 10000);
    config.max_subscriptions_per_account =
        read_size(delivery, "max_subscriptions_per_account",
                  config.max_subscriptions_per_account, 1, 1000);
    config.endpoint_max_length =
        read_size(delivery, "endpoint_max_length", config.endpoint_max_length, 128,
                  65536);
    config.allow_insecure_test_endpoints =
        read_bool(delivery, "allow_insecure_test_endpoints",
                  config.allow_insecure_test_endpoints);
    config.standard_push_domains = read_standard_domains(delivery);
    config.rate_limit = parse_rate_limit_config(delivery);
    return config;
}

int backoff_seconds_for(const push_delivery_config& config, int attempt) {
    if (config.backoff_seconds.empty()) return 30;
    const int index = std::clamp(attempt, 0,
                                 static_cast<int>(config.backoff_seconds.size()) - 1);
    return config.backoff_seconds[static_cast<std::size_t>(index)];
}

int jittered_seconds(int base_seconds) {
    thread_local std::mt19937 generator(std::random_device{}());
    std::uniform_real_distribution<double> distribution(0.8, 1.2);
    const double value = static_cast<double>(std::max(0, base_seconds)) *
                         distribution(generator);
    return std::max(1, static_cast<int>(std::lround(value)));
}

}  // namespace

PushDispatcher& PushDispatcher::instance() {
    static PushDispatcher dispatcher;
    return dispatcher;
}

PushDispatcher::~PushDispatcher() {
    shutdown();
}

void PushDispatcher::configure(const nlohmann::json& push_config) {
    const push_delivery_config next = parse_push_delivery_config(push_config);

    push_delivery_config applied = next;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (started_ && (config_.worker_count != applied.worker_count ||
                         config_.queue_capacity != applied.queue_capacity)) {
            push_log("warn",
                     "delivery worker_count/queue_capacity changes require a restart; "
                     "keeping the running values");
            applied.worker_count = config_.worker_count;
            applied.queue_capacity = config_.queue_capacity;
        }
        config_ = applied;
    }

    endpoint_policy_.configure(push_endpoint_policy_config{
        applied.standard_push_domains,
        applied.allow_insecure_test_endpoints,
        applied.endpoint_max_length,
    });
    rate_limiter_.configure(applied.rate_limit);

    push_log("info",
             "configured workers=" + std::to_string(applied.worker_count) +
                 " queue=" + std::to_string(applied.queue_capacity) +
                 " standard_domains=" +
                 std::to_string(applied.standard_push_domains.size()) +
                 (applied.allow_insecure_test_endpoints ? " test_mode=1" : ""));
}

void PushDispatcher::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
    started_ = true;
    stopping_ = false;
    const std::size_t count = std::max<std::size_t>(1, config_.worker_count);
    workers_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        workers_.emplace_back([this]() { worker_loop(); });
    }
    push_log("info", "started " + std::to_string(count) + " worker(s)");
}

void PushDispatcher::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ && workers_.empty()) return;
        stopping_ = true;
        const std::size_t dropped_events = event_queue_.size();
        const std::size_t dropped_deliveries = delivery_queue_.size();
        const std::size_t dropped_retries = retry_queue_.size();
        event_queue_.clear();
        delivery_queue_.clear();
        retry_queue_.clear();
        push_log("info",
                 "shutdown dropping events=" + std::to_string(dropped_events) +
                     " deliveries=" + std::to_string(dropped_deliveries) +
                     " retries=" + std::to_string(dropped_retries));
    }
    condition_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        workers_.clear();
        started_ = false;
    }
}

bool PushDispatcher::enqueue_chat_event(chat_push_event event) {
    const int64_t now = now_ms();
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return false;
    return enqueue_event_locked(push_event{std::move(event)}, now);
}

bool PushDispatcher::enqueue_test_event(test_push_event event) {
    const int64_t now = now_ms();
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return false;
    if (!enqueue_event_locked(push_event{std::move(event)}, now)) return false;
    counters_.test_pings_enqueued.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool PushDispatcher::enqueue_account_event(account_push_event event) {
    const int64_t now = now_ms();
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return false;
    if (!enqueue_event_locked(push_event{std::move(event)}, now)) return false;
    counters_.account_notifications_enqueued.fetch_add(1,
                                                       std::memory_order_relaxed);
    return true;
}

bool PushDispatcher::enqueue_event_locked(push_event event, int64_t now) {
    prune_stale_locked(now);

    if (auto* chat_event = std::get_if<chat_push_event>(&event)) {
        const std::size_t high_water = static_cast<std::size_t>(
            static_cast<double>(config_.queue_capacity) *
            std::clamp(config_.coalesce_high_water, 0.0, 1.0));
        if (!chat_event->contains_at_token && event_queue_.size() >= high_water) {
            coalesce_locked(chat_event->chat_id);
        }
    }

    if (event_queue_.size() >= config_.queue_capacity) {
        event_queue_.pop_front();
        counters_.events_dropped_full.fetch_add(1, std::memory_order_relaxed);
        push_log("warn", "event queue full; dropped oldest pending event");
    }

    event_queue_.push_back(std::move(event));
    counters_.events_enqueued.fetch_add(1, std::memory_order_relaxed);
    condition_.notify_one();
    return true;
}

bool PushDispatcher::coalesce_locked(const std::string& chat_id) {
    for (auto it = event_queue_.begin(); it != event_queue_.end(); ++it) {
        auto* chat_event = std::get_if<chat_push_event>(&*it);
        if (chat_event == nullptr || chat_event->chat_id != chat_id) continue;
        if (chat_event->contains_at_token) continue;
        event_queue_.erase(it);
        counters_.events_coalesced.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

void PushDispatcher::prune_stale_locked(int64_t now) {
    const int64_t max_age_ms = config_.max_event_age_seconds * 1000;
    while (!event_queue_.empty()) {
        const int64_t age = now - std::visit(
            [](const auto& event) { return event.enqueued_at_ms; },
            event_queue_.front());
        if (age <= max_age_ms) break;
        event_queue_.pop_front();
        counters_.events_dropped_stale.fetch_add(1, std::memory_order_relaxed);
    }
}

void PushDispatcher::enqueue_delivery(push_delivery delivery) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopping_ && delivery_queue_.size() < config_.queue_capacity) {
            delivery_queue_.push_back(std::move(delivery));
            queued = true;
        }
    }
    if (queued) {
        condition_.notify_one();
        return;
    }
    if (stopping_) return;
    // Backpressure: the event worker handles this delivery inline instead of
    // growing the queue or dropping it.
    process_delivery(std::move(delivery));
}

void PushDispatcher::worker_loop() {
    for (;;) {
        std::optional<push_event> event;
        std::optional<push_delivery> delivery;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                if (stopping_) return;
                const int64_t now = now_ms();

                if (!retry_queue_.empty() && retry_queue_.begin()->first <= now) {
                    auto it = retry_queue_.begin();
                    delivery = std::move(it->second);
                    retry_queue_.erase(it);
                    break;
                }
                if (!delivery_queue_.empty()) {
                    delivery = std::move(delivery_queue_.front());
                    delivery_queue_.pop_front();
                    break;
                }
                if (!event_queue_.empty()) {
                    event = std::move(event_queue_.front());
                    event_queue_.pop_front();
                    break;
                }

                if (retry_queue_.empty()) {
                    condition_.wait(lock);
                    continue;
                }
                const int64_t wake = next_wake_ms_locked(now);
                if (wake > now) {
                    condition_.wait_until(
                        lock, std::chrono::system_clock::now() +
                                  std::chrono::milliseconds(wake - now));
                } else {
                    condition_.wait(lock);
                }
            }
        }

        try {
            if (event.has_value()) process_event(*event);
            if (delivery.has_value()) process_delivery(std::move(*delivery));
        } catch (const std::exception& error) {
            counters_.worker_errors.fetch_add(1, std::memory_order_relaxed);
            push_log("error", std::string("worker exception: ") + error.what());
        } catch (...) {
            counters_.worker_errors.fetch_add(1, std::memory_order_relaxed);
            push_log("error", "worker exception: unknown");
        }
    }
}

void PushDispatcher::process_event(const push_event& event) {
    const push_delivery_config config = config_snapshot();
    maybe_prune_subscriptions(now_ms());
    const int64_t age_ms = now_ms() - std::visit(
        [](const auto& value) { return value.enqueued_at_ms; }, event);
    if (age_ms > config.max_event_age_seconds * 1000) {
        counters_.events_dropped_stale.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    push_delivery_build build;
    if (const auto* chat_event = std::get_if<chat_push_event>(&event)) {
        build = ChatService::instance().build_chat_push_deliveries(*chat_event);
    } else if (const auto* test_event = std::get_if<test_push_event>(&event)) {
        auto delivery = ChatService::instance().build_test_push_delivery(*test_event);
        if (delivery.has_value()) build.deliveries.push_back(std::move(*delivery));
    } else if (const auto* account_event =
                   std::get_if<account_push_event>(&event)) {
        build =
            ChatService::instance().build_account_push_deliveries(*account_event);
    }
    if (build.collapsed_recipients > 0) {
        counters_.recipients_collapsed.fetch_add(build.collapsed_recipients,
                                                  std::memory_order_relaxed);
        push_log("info", "account fan-out collapsed=" +
                             std::to_string(build.collapsed_recipients));
    }

    if (build.deliveries.size() > config.max_deliveries_per_event) {
        const std::size_t dropped =
            build.deliveries.size() - config.max_deliveries_per_event;
        counters_.deliveries_dropped_event_cap.fetch_add(
            dropped, std::memory_order_relaxed);
        push_log("warn", "event delivery cap reached; dropped=" +
                             std::to_string(dropped));
        build.deliveries.resize(config.max_deliveries_per_event);
    }

    for (auto& delivery : build.deliveries) {
        enqueue_delivery(std::move(delivery));
    }
}

void PushDispatcher::process_delivery(push_delivery delivery) {
    const push_delivery_config config = config_snapshot();
    const int64_t now = now_ms();

    // A queued or retried delivery must not outlive an unsubscribe, a 410
    // prune, or an explicit removal. Re-check the PK before any network work.
    bool subscription_exists = false;
    ChatDB::instance().db()
        << "SELECT 1 FROM push_subscriptions WHERE id = ? AND pruned_at IS NULL LIMIT 1;"
        << delivery.subscription.id
        >> [&](int) { subscription_exists = true; };
    if (!subscription_exists) {
        push_log("info", "delivery skipped: subscription no longer active");
        return;
    }

    if (config.max_delivery_age_seconds > 0 &&
        now - delivery.enqueued_at_ms > config.max_delivery_age_seconds * 1000) {
        counters_.deliveries_dropped_stale.fetch_add(1, std::memory_order_relaxed);
        push_log("info", "delivery dropped: stale sub=" + delivery.subscription.id);
        return;
    }

    push_endpoint_error endpoint_error = push_endpoint_error::none;
    auto endpoint = validate_endpoint(delivery.subscription.endpoint, endpoint_error);
    if (!endpoint.has_value()) {
        if (endpoint_error == push_endpoint_error::dns_failure) {
            increment_subscription_failure(delivery.subscription.id, "dns_failure", 0);
            record_delivery_observation(delivery.subscription.host, "retryable", 0, 0);
            delivery.attempt += 1;
            if (delivery.attempt < config.max_attempts) {
                const int delay = jittered_seconds(backoff_seconds_for(config, delivery.attempt - 1));
                schedule_retry(std::move(delivery), now + static_cast<int64_t>(delay) * 1000);
            } else {
                counters_.deliveries_exhausted.fetch_add(1, std::memory_order_relaxed);
                push_log("warn", "delivery exhausted after DNS failures sub=" +
                                     delivery.subscription.id);
            }
            return;
        }

        if (endpoint_error != push_endpoint_error::private_address) {
            delete_subscription(delivery.subscription.id);
        }
        counters_.deliveries_policy_rejected.fetch_add(1, std::memory_order_relaxed);
        push_log("warn", "endpoint rejected reason=" +
                             push_endpoint_error_name(endpoint_error) +
                             (endpoint_error == push_endpoint_error::private_address
                                  ? " (subscription retained)"
                                  : ""));
        return;
    }

    delivery.subscription.endpoint = endpoint->endpoint;
    delivery.subscription.scheme = endpoint->scheme;
    delivery.subscription.host = endpoint->host;
    delivery.subscription.port = endpoint->port;
    delivery.subscription.resolved_ip = endpoint->resolved_ip;
    delivery.subscription.audience = endpoint->audience;
    delivery.subscription.test_endpoint = endpoint->test_endpoint;
    delivery.standard_domain = endpoint->standard_domain;

    int retry_after = config.rate_limit.retry_after_seconds;
    bool rate_limit_ok = rate_limiter_.allow_overall_delivery(now, retry_after);
    if (rate_limit_ok && !endpoint->standard_domain) {
        rate_limit_ok = rate_limiter_.allow_delivery(
            delivery.account_id, endpoint->domain, now, retry_after);
    }
    if (!rate_limit_ok) {
        counters_.deliveries_rate_limited.fetch_add(1, std::memory_order_relaxed);
        delivery.rate_limit_deferrals += 1;
        if (delivery.rate_limit_deferrals <= config.rate_limit.max_deferrals) {
            schedule_retry(std::move(delivery),
                           now + static_cast<int64_t>(retry_after) * 1000);
        } else {
            push_log("warn", "delivery dropped after rate-limit deferrals host=" +
                                 endpoint->host);
        }
        return;
    }

    const push_send_result result = PushSender::instance().send(
        delivery.subscription, delivery.message, config.request_timeout_ms);
    counters_.deliveries_started.fetch_add(1, std::memory_order_relaxed);

    switch (result.outcome) {
        case PushSender::outcome::ok:
            mark_subscription_success(delivery.subscription.id);
            record_delivery_observation(endpoint->host, "ok", result.http_status,
                                         result.elapsed_ms);
            counters_.deliveries_ok.fetch_add(1, std::memory_order_relaxed);
            if (delivery.kind == push_event_kind::test_notification) {
                counters_.test_pings_delivered.fetch_add(1, std::memory_order_relaxed);
            } else if (delivery.kind == push_event_kind::account_notification) {
                counters_.account_notifications_delivered.fetch_add(
                    1, std::memory_order_relaxed);
            }
            push_log("info", "delivered host=" + endpoint->host +
                                 " sub=" + delivery.subscription.id +
                                 " http=" + std::to_string(result.http_status) +
                                 " ms=" + std::to_string(result.elapsed_ms));
            break;
        case PushSender::outcome::gone:
            tombstone_subscription(delivery.subscription.id, "gone");
            record_delivery_observation(endpoint->host, "gone", result.http_status,
                                         result.elapsed_ms);
            counters_.deliveries_gone.fetch_add(1, std::memory_order_relaxed);
            push_log("info", "tombstoned gone sub=" + delivery.subscription.id +
                                 " host=" + endpoint->host);
            break;
        case PushSender::outcome::retryable:
            increment_subscription_failure(delivery.subscription.id, "retryable",
                                           result.http_status);
            record_delivery_observation(endpoint->host, "retryable", result.http_status,
                                         result.elapsed_ms);
            counters_.deliveries_retryable.fetch_add(1, std::memory_order_relaxed);
            delivery.attempt += 1;
            if (delivery.attempt < config.max_attempts) {
                const int delay = jittered_seconds(backoff_seconds_for(config, delivery.attempt - 1));
                push_log("warn", "retry host=" + endpoint->host +
                                     " sub=" + delivery.subscription.id +
                                     " attempt=" + std::to_string(delivery.attempt) +
                                     " in=" + std::to_string(delay) + "s");
                schedule_retry(std::move(delivery), now + static_cast<int64_t>(delay) * 1000);
            } else {
                counters_.deliveries_exhausted.fetch_add(1, std::memory_order_relaxed);
                push_log("warn", "delivery exhausted host=" + endpoint->host +
                                     " sub=" + delivery.subscription.id);
            }
            break;
        case PushSender::outcome::key_missing:
            tombstone_subscription(delivery.subscription.id, "key_missing");
            counters_.deliveries_key_missing.fetch_add(1, std::memory_order_relaxed);
            push_log("warn", "tombstoned key_missing sub=" + delivery.subscription.id);
            break;
        case PushSender::outcome::not_configured:
            push_log("warn", "delivery skipped: push not configured");
            break;
    }
}

void PushDispatcher::schedule_retry(push_delivery delivery, int64_t not_before_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return;
    if (retry_queue_.size() >= config_.queue_capacity) {
        retry_queue_.erase(retry_queue_.begin());
        counters_.events_dropped_full.fetch_add(1, std::memory_order_relaxed);
        push_log("warn", "retry queue full; dropped oldest retry");
    }
    delivery.not_before_ms = not_before_ms;
    retry_queue_.emplace(not_before_ms, std::move(delivery));
    condition_.notify_one();
}

int64_t PushDispatcher::next_wake_ms_locked(int64_t now) const {
    (void)now;
    if (retry_queue_.empty()) return std::numeric_limits<int64_t>::max();
    return retry_queue_.begin()->first;
}

push_delivery_config PushDispatcher::config_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void PushDispatcher::mark_subscription_success(const std::string& id) {
    ChatDB::instance().db()
        << "UPDATE push_subscriptions SET last_success_at = ?, fail_count = 0, "
           "first_failure_at = NULL, last_failure_at = NULL, last_failure_status = 0, "
           "last_failure_reason = '' WHERE id = ?;"
        << now_ms() / 1000 << id;
}

void PushDispatcher::increment_subscription_failure(const std::string& id,
                                                     const std::string& reason,
                                                     long http_status) {
    const int64_t now = now_ms() / 1000;
    ChatDB::instance().db()
        << "UPDATE push_subscriptions SET fail_count = fail_count + 1, "
           "failure_count = failure_count + 1, "
           "first_failure_at = COALESCE(first_failure_at, ?), "
           "last_failure_at = ?, last_failure_status = ?, last_failure_reason = ? "
           "WHERE id = ?;"
        << now << now << static_cast<int>(http_status) << reason << id;
}

void PushDispatcher::tombstone_subscription(const std::string& id,
                                            const std::string& reason) {
    ChatDB::instance().db()
        << "UPDATE push_subscriptions SET pruned_at = ?, prune_reason = ? "
           "WHERE id = ? AND pruned_at IS NULL;"
        << now_ms() / 1000 << reason << id;
    counters_.subscriptions_tombstoned.fetch_add(1, std::memory_order_relaxed);
}

void PushDispatcher::delete_subscription(const std::string& id) {
    ChatDB::instance().db() << "DELETE FROM push_subscriptions WHERE id = ?;" << id;
}

void PushDispatcher::record_delivery_observation(const std::string& host,
                                                 const std::string& outcome,
                                                 long http_status,
                                                 int64_t elapsed_ms) {
    if (host.empty()) return;
    const int64_t now = now_ms() / 1000;
    ChatDB::instance().db()
        << "INSERT INTO push_delivery_daily "
           "(day, host, outcome, http_status, attempts, latency_ms_total, last_seen_at) "
           "VALUES (?, ?, ?, ?, 1, ?, ?) "
           "ON CONFLICT (day, host, outcome, http_status) DO UPDATE SET "
           "attempts = push_delivery_daily.attempts + 1, "
           "latency_ms_total = push_delivery_daily.latency_ms_total + excluded.latency_ms_total, "
           "last_seen_at = excluded.last_seen_at;"
        << static_cast<int64_t>(now / 86400) << host << outcome
        << static_cast<int>(http_status) << elapsed_ms << now;
}

bool PushDispatcher::domain_is_healthy(const std::string& host,
                                       int64_t now_seconds) {
    if (host.empty()) return true;
    const push_delivery_config config = config_snapshot();
    const int64_t window_start = now_seconds - config.domain_health_window_seconds;
    int64_t attempts = 0;
    int64_t successes = 0;
    ChatDB::instance().db()
        << "SELECT COALESCE(SUM(attempts), 0), "
           "COALESCE(SUM(CASE WHEN outcome = 'ok' THEN attempts ELSE 0 END), 0) "
           "FROM push_delivery_daily WHERE host = ? AND day >= ?;"
        << host << static_cast<int64_t>(window_start / 86400)
        >> [&](int64_t total, int64_t ok) {
               attempts = total;
               successes = ok;
           };
    if (attempts < config.domain_health_min_samples) return true;
    const double failure_rate =
        static_cast<double>(attempts - successes) / static_cast<double>(attempts);
    return failure_rate <= config.domain_health_max_failure_rate;
}

void PushDispatcher::maybe_prune_subscriptions(int64_t now_ms_value) {
    const push_delivery_config config = config_snapshot();
    const int64_t last = last_prune_check_ms_.load(std::memory_order_relaxed);
    if (last > 0 &&
        now_ms_value - last < config.prune_check_interval_seconds * 1000) {
        return;
    }
    last_prune_check_ms_.store(now_ms_value, std::memory_order_relaxed);

    const int64_t now_seconds = now_ms_value / 1000;
    const int64_t cutoff = now_seconds - config.prune_after_seconds;

    struct candidate {
        std::string id;
        std::string endpoint;
    };
    std::vector<candidate> candidates;
    ChatDB::instance().db()
        << "SELECT id, endpoint FROM push_subscriptions "
           "WHERE pruned_at IS NULL AND first_failure_at IS NOT NULL "
           "AND first_failure_at <= ? AND failure_count >= ?;"
        << cutoff << config.prune_min_failures
        >> [&](std::string id, std::string endpoint) {
               candidates.push_back({std::move(id), std::move(endpoint)});
           };

    for (const auto& item : candidates) {
        std::string host;
        const auto scheme_end = item.endpoint.find("://");
        if (scheme_end != std::string::npos) {
            const auto authority_start = scheme_end + 3;
            const auto authority_end = item.endpoint.find('/', authority_start);
            host = item.endpoint.substr(
                authority_start,
                authority_end == std::string::npos
                    ? std::string::npos
                    : authority_end - authority_start);
        }
        if (!domain_is_healthy(host, now_seconds)) {
            push_log("warn", "prune deferred: provider degraded host=" + host);
            continue;
        }
        tombstone_subscription(item.id, "sustained_failure");
        push_log("info", "tombstoned sustained_failure sub=" + item.id +
                             " host=" + host);
    }

    purge_tombstoned_subscriptions(now_seconds);
}

void PushDispatcher::purge_tombstoned_subscriptions(int64_t now_seconds) {
    const push_delivery_config config = config_snapshot();
    const int64_t cutoff = now_seconds - config.tombstone_retention_seconds;
    ChatDB::instance().db()
        << "DELETE FROM push_subscriptions WHERE pruned_at IS NOT NULL AND pruned_at < ?;"
        << cutoff;

    constexpr int64_t k_daily_stats_retention_seconds = 180LL * 86400LL;
    const int64_t stats_cutoff_day =
        (now_seconds - k_daily_stats_retention_seconds) / 86400;
    ChatDB::instance().db()
        << "DELETE FROM push_delivery_daily WHERE day < ?;"
        << stats_cutoff_day;
}

std::optional<push_endpoint_info> PushDispatcher::validate_endpoint(
    const std::string& endpoint, push_endpoint_error& error) const {
    return endpoint_policy_.validate(endpoint, error);
}

bool PushDispatcher::allow_subscription(int64_t account_id,
                                        const push_endpoint_info& endpoint,
                                        int& retry_after_seconds) {
    retry_after_seconds = 0;
    if (endpoint.standard_domain) return true;
    return rate_limiter_.allow_subscription(account_id, endpoint.domain, now_ms(),
                                            retry_after_seconds);
}

bool PushDispatcher::allow_delivery(int64_t account_id,
                                    const push_endpoint_info& endpoint,
                                    int& retry_after_seconds) {
    retry_after_seconds = 0;
    const int64_t now = now_ms();
    if (!rate_limiter_.allow_overall_delivery(now, retry_after_seconds)) {
        return false;
    }
    if (endpoint.standard_domain) return true;
    return rate_limiter_.allow_delivery(account_id, endpoint.domain, now,
                                        retry_after_seconds);
}

push_delivery_stats PushDispatcher::stats() const {
    push_delivery_stats result;
    result.events_enqueued = counters_.events_enqueued.load(std::memory_order_relaxed);
    result.events_coalesced = counters_.events_coalesced.load(std::memory_order_relaxed);
    result.events_dropped_full =
        counters_.events_dropped_full.load(std::memory_order_relaxed);
    result.events_dropped_stale =
        counters_.events_dropped_stale.load(std::memory_order_relaxed);
    result.deliveries_started =
        counters_.deliveries_started.load(std::memory_order_relaxed);
    result.deliveries_ok = counters_.deliveries_ok.load(std::memory_order_relaxed);
    result.deliveries_retryable =
        counters_.deliveries_retryable.load(std::memory_order_relaxed);
    result.deliveries_gone = counters_.deliveries_gone.load(std::memory_order_relaxed);
    result.deliveries_exhausted =
        counters_.deliveries_exhausted.load(std::memory_order_relaxed);
    result.deliveries_rate_limited =
        counters_.deliveries_rate_limited.load(std::memory_order_relaxed);
    result.deliveries_policy_rejected =
        counters_.deliveries_policy_rejected.load(std::memory_order_relaxed);
    result.deliveries_dropped_event_cap =
        counters_.deliveries_dropped_event_cap.load(std::memory_order_relaxed);
    result.deliveries_dropped_stale =
        counters_.deliveries_dropped_stale.load(std::memory_order_relaxed);
    result.deliveries_key_missing =
        counters_.deliveries_key_missing.load(std::memory_order_relaxed);
    result.subscriptions_tombstoned =
        counters_.subscriptions_tombstoned.load(std::memory_order_relaxed);
    result.recipients_collapsed =
        counters_.recipients_collapsed.load(std::memory_order_relaxed);
    result.test_pings_enqueued =
        counters_.test_pings_enqueued.load(std::memory_order_relaxed);
    result.test_pings_delivered =
        counters_.test_pings_delivered.load(std::memory_order_relaxed);
    result.account_notifications_enqueued =
        counters_.account_notifications_enqueued.load(std::memory_order_relaxed);
    result.account_notifications_delivered =
        counters_.account_notifications_delivered.load(std::memory_order_relaxed);
    result.worker_errors = counters_.worker_errors.load(std::memory_order_relaxed);
    return result;
}

std::size_t PushDispatcher::pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return event_queue_.size() + delivery_queue_.size() + retry_queue_.size();
}

std::size_t PushDispatcher::max_subscriptions_per_account() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.max_subscriptions_per_account;
}

}  // namespace chat
