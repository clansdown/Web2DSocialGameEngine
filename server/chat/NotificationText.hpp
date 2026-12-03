#pragma once
// Pure helpers for account-notification push copy. They intentionally have no
// database or TextManager dependency so they can be unit-tested directly.
#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace chat {

inline std::string notification_text_arg_to_string(const nlohmann::json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_null()) return std::string();
    return value.dump();
}

inline std::string render_notification_text_args(
    std::string text, const nlohmann::json& args) {
    if (!args.is_object()) return text;
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (it.key().empty()) continue;
        const std::string token = "{" + it.key() + "}";
        const std::string replacement = notification_text_arg_to_string(it.value());
        std::size_t start = 0;
        while ((start = text.find(token, start)) != std::string::npos) {
            text.replace(start, token.size(), replacement);
            start += replacement.size();
        }
    }
    return text;
}

inline std::string notification_push_url(const std::string& route) {
    if (route.empty()) return "/#/";
    if (route.rfind("#/", 0) == 0) return "/" + route;
    if (route.rfind("/#/", 0) == 0) return route;
    return "/#/";
}

inline std::string notification_push_body_text_id(
    std::string_view kind, std::string_view fallback_text_id) {
    if (kind == "support_reply") return "push_notification_support_reply_body";
    if (kind == "support_ticket") return "push_notification_support_ticket_body";
    return std::string(fallback_text_id);
}

}  // namespace chat
