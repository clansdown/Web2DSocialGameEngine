#pragma once
// Web Push delivery: VAPID (ES256 JWT) + RFC 8291 aes128gcm payload encryption,
// POSTed to the subscription endpoint via libcurl. Subscriptions are keyed on
// account; one logical notification is fanned out to every account endpoint.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include "chat/PushTypes.hpp"

namespace chat {

struct push_send_result;

// Serializes the account-level notification envelope. The addressed character
// is deliberately omitted; title/body/chat/url are the only wire fields.
std::string make_push_payload_json(const push_message& message);

class PushSender {
public:
    static PushSender& instance() {
        static PushSender inst;
        return inst;
    }

    // (Re)loads the VAPID keyring from game/config/push.json.
    void configure(const nlohmann::json& push_config);

    bool configured() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return vapid_keys_.find(current_key_id_) != vapid_keys_.end();
    }
    std::string public_key() const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = vapid_keys_.find(current_key_id_);
        return it == vapid_keys_.end() ? std::string() : it->second.public_key;
    }
    std::string key_id() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return current_key_id_;
    }
    std::string notification_icon() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return notification_icon_;
    }
    std::string notification_badge() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return notification_badge_;
    }

    // Delivery outcome.
    enum class outcome { ok, retryable, gone, key_missing, not_configured };

    // Encrypts + delivers one notification. `gone` means the subscription is
    // dead (404/410) and should be deleted. `resolved_ip`, `audience`, and
    // `test_endpoint` on the subscription must be filled by PushEndpointPolicy.
    push_send_result send(const push_subscription& subscription,
                          const push_message& message, int timeout_ms);

private:
    PushSender() = default;

    struct vapid_key_material {
        std::string public_key;
        std::string private_key;
    };

    std::map<std::string, vapid_key_material> vapid_keys_;
    std::string vapid_subject_ = "mailto:admin@example.com";
    std::string current_key_id_;
    std::string notification_icon_;
    std::string notification_badge_;
    int ttl_ = 2419200;
    mutable std::mutex mutex_;
};

struct push_send_result {
    PushSender::outcome outcome = PushSender::outcome::retryable;
    long http_status = 0;
    int curl_code = 0;
    int64_t elapsed_ms = 0;
};

}  // namespace chat
