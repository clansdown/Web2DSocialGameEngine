#pragma once
// Web Push delivery: VAPID (ES256 JWT) + RFC 8291 aes128gcm payload encryption,
// POSTed to the subscription endpoint via libcurl. Subscriptions are keyed on
// account; the payload names the addressed character.
#include <nlohmann/json.hpp>
#include <cstdint>
#include <mutex>
#include <string>

#include "chat/PushTypes.hpp"

namespace chat {

struct push_send_result;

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
        return !vapid_public_.empty() && !vapid_private_.empty();
    }
    std::string public_key() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return vapid_public_;
    }
    std::string key_id() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return current_key_id_;
    }

    // Delivery outcome.
    enum class outcome { ok, retryable, gone, not_configured };

    // Encrypts + delivers one notification. `gone` means the subscription is
    // dead (404/410) and should be deleted. `resolved_ip`, `audience`, and
    // `test_endpoint` on the subscription must be filled by PushEndpointPolicy.
    push_send_result send(const push_subscription& subscription,
                          const push_message& message, int timeout_ms);

private:
    PushSender() = default;

    std::string vapid_public_;
    std::string vapid_private_;
    std::string vapid_subject_ = "mailto:admin@example.com";
    std::string current_key_id_;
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
