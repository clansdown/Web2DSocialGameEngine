// Pure unit test for account-notification text/url helpers and the canonical
// notification-kind registry. No database or network is required.

#include "chat/NotificationText.hpp"
#include "staff/StaffTypes.hpp"

#include <iostream>
#include <string>

int main() {
    using nlohmann::json;

    const json args = {
        {"character_name", "Alys"},
        {"count", 3},
        {"enabled", true},
        {"missing", nullptr},
        {"details", json{{"ticket", "t_1"}}},
    };
    const std::string rendered = chat::render_notification_text_args(
        "{character_name} has {count} notices ({enabled}, {missing}, {details}, {unknown})",
        args);
    const std::string expected =
        "Alys has 3 notices (true, , {\"ticket\":\"t_1\"}, {unknown})";
    if (rendered != expected) {
        std::cerr << "notification_text_test: arg rendering mismatch: "
                  << rendered << std::endl;
        return 1;
    }

    if (chat::notification_push_url("") != "/#/") {
        std::cerr << "notification_text_test: empty route mismatch" << std::endl;
        return 1;
    }
    if (chat::notification_push_url("#/activity/support/t_1") !=
        "/#/activity/support/t_1") {
        std::cerr << "notification_text_test: activity route mismatch" << std::endl;
        return 1;
    }
    if (chat::notification_push_url("/#/activity/chat") !=
        "/#/activity/chat") {
        std::cerr << "notification_text_test: absolute route mismatch" << std::endl;
        return 1;
    }
    if (chat::notification_push_url("https://example.com") != "/#/") {
        std::cerr << "notification_text_test: foreign route mismatch" << std::endl;
        return 1;
    }

    if (chat::notification_push_body_text_id("support_reply",
                                             "ui_notification_support_reply") !=
        "push_notification_support_reply_body") {
        std::cerr << "notification_text_test: support reply body mismatch"
                  << std::endl;
        return 1;
    }
    if (chat::notification_push_body_text_id("support_ticket",
                                             "ui_notification_support_ticket") !=
        "push_notification_support_ticket_body") {
        std::cerr << "notification_text_test: support ticket body mismatch"
                  << std::endl;
        return 1;
    }
    if (chat::notification_push_body_text_id("friend_request",
                                             "ui_notification_friend_request") !=
        "ui_notification_friend_request") {
        std::cerr << "notification_text_test: fallback body mismatch"
                  << std::endl;
        return 1;
    }

    const auto* support =
        staff::find_notification_kind("support_reply");
    if (support == nullptr || !support->push_default ||
        support->title_text_id.empty() ||
        support->settings_label_text_id.empty()) {
        std::cerr << "notification_text_test: support registry mismatch"
                  << std::endl;
        return 1;
    }
    const auto* invite = staff::find_notification_kind("group_invite");
    if (invite == nullptr || invite->push_default) {
        std::cerr << "notification_text_test: group invite default mismatch"
                  << std::endl;
        return 1;
    }
    if (staff::find_notification_kind("not_a_kind") != nullptr) {
        std::cerr << "notification_text_test: unknown kind accepted" << std::endl;
        return 1;
    }

    std::cout << "notification_text_test: PASS" << std::endl;
    return 0;
}
