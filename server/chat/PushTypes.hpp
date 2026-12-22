#pragma once
// Shared Web Push delivery types. The transport (PushSender) and the delivery
// pipeline (PushDispatcher) both use these structs so a subscription or message
// never has two subtly different shapes.
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace chat {

// A push subscription row plus runtime endpoint-policy fields. The runtime
// fields are filled by PushEndpointPolicy immediately before a delivery and are
// never persisted to PostgreSQL.
struct push_subscription {
    std::string id;
    std::string device_id;
    std::string endpoint;
    std::string p256dh;
    std::string auth;
    std::string vapid_key_id;

    std::string scheme;
    std::string host;
    int port = 443;
    std::string resolved_ip;
    std::string audience;
    bool test_endpoint = false;
};

struct push_message {
    std::string title;
    std::string body;
    std::string summary;
    std::string more_suffix;
    std::string icon;
    std::string badge;
    std::string chat_id;
    // Internal delivery metadata only. Account-level pushes never serialize a
    // character id, because one account may have several eligible characters.
    std::string character_id;
    std::string message_id;
    int64_t message_seq = 0;
    int64_t timestamp_ms = 0;
    bool preview_enabled = true;
    std::string url;
    // Account-notification payload metadata. Chat/test pushes leave these empty.
    std::string notification_id;
    std::string notification_kind;
    std::string tag;
};

enum class push_event_kind {
    chat_message,
    test_notification,
    account_notification
};

// An immutable snapshot of a sent chat message. Recipients, preferences, and
// subscriptions are resolved by a dispatcher worker, not by the HTTP handler.
struct chat_push_event {
    std::string event_id;
    int64_t enqueued_at_ms = 0;
    std::string chat_id;
    int64_t author_character_id = 0;
    std::string message_id;
    int64_t message_version = 0;
    int64_t message_seq = 0;
    int64_t created_at_ms = 0;
    std::string body;
    std::string source_language;
    std::string safe_message_id;
    // Any '@' in the body means a mention may be present. Such events are never
    // coalesced under queue pressure, so a mention cannot be hidden by a newer
    // non-mention message.
    bool contains_at_token = false;
};

// A single-device "Notifications set up." check enqueued by subscribePush.
struct test_push_event {
    std::string event_id;
    int64_t enqueued_at_ms = 0;
    int64_t account_id = 0;
    int64_t character_id = 0;
    std::string subscription_id;
    std::string language;
};

// One staff inbox notification. The dispatcher resolves the account language,
// per-kind preference, character eligibility, and subscriptions.
struct account_push_event {
    std::string event_id;
    int64_t enqueued_at_ms = 0;
    int64_t account_id = 0;
    int64_t character_id = 0;
    std::string notification_id;
    std::string kind;
    std::string text_id;
    nlohmann::json text_args = nlohmann::json::object();
    std::string route;
};

using push_event =
    std::variant<chat_push_event, test_push_event, account_push_event>;

// One delivery attempt for one subscription. Retry jobs preserve the exact
// subscription and message that failed, so a later retry cannot accidentally
// target a different device or a changed chat body.
struct push_delivery {
    push_event_kind kind = push_event_kind::chat_message;
    std::string event_id;
    int64_t enqueued_at_ms = 0;
    int64_t account_id = 0;
    int64_t character_id = 0;
    push_subscription subscription;
    push_message message;
    int attempt = 0;
    int rate_limit_deferrals = 0;
    int64_t not_before_ms = 0;
    bool standard_domain = false;
};

// Result of one event fan-out. Account grouping collapses eligible characters
// before endpoint fan-out; collapsed_recipients observes that reduction.
struct push_delivery_build {
    std::vector<push_delivery> deliveries;
    uint64_t collapsed_recipients = 0;
};

// Plain snapshot returned by PushDispatcher::stats(). The dispatcher keeps
// atomics internally; callers never observe a partially updated struct.
struct push_delivery_stats {
    uint64_t events_enqueued = 0;
    uint64_t events_coalesced = 0;
    uint64_t events_dropped_full = 0;
    uint64_t events_dropped_stale = 0;
    uint64_t deliveries_started = 0;
    uint64_t deliveries_ok = 0;
    uint64_t deliveries_retryable = 0;
    uint64_t deliveries_gone = 0;
    uint64_t deliveries_exhausted = 0;
    uint64_t deliveries_rate_limited = 0;
    uint64_t deliveries_policy_rejected = 0;
    uint64_t deliveries_dropped_event_cap = 0;
    uint64_t deliveries_dropped_stale = 0;
    uint64_t deliveries_key_missing = 0;
    uint64_t subscriptions_tombstoned = 0;
    uint64_t recipients_collapsed = 0;
    uint64_t test_pings_enqueued = 0;
    uint64_t test_pings_delivered = 0;
    uint64_t account_notifications_enqueued = 0;
    uint64_t account_notifications_delivered = 0;
    uint64_t worker_errors = 0;
};

}  // namespace chat
