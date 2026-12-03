// Standalone transport test: generate a P-256 VAPID keypair and a P-256
// subscription key, start a loopback HTTP mock, and verify PushSender encrypts
// and POSTs successfully. This exercises the OpenSSL EC import path that is not
// covered by the config linter or the SQL smoke tests.
#include "chat/PushSender.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct p256_keys {
    std::vector<unsigned char> public_key;
    std::vector<unsigned char> private_key;
};

std::string base64url(const unsigned char* data, size_t length) {
    std::string encoded;
    encoded.resize(4 * ((length + 2) / 3));
    const int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(encoded.data()), data,
        static_cast<int>(length));
    encoded.resize(static_cast<size_t>(written));
    for (char& character : encoded) {
        if (character == '+') character = '-';
        else if (character == '/') character = '_';
    }
    while (!encoded.empty() && encoded.back() == '=') encoded.pop_back();
    return encoded;
}

bool generate_p256(p256_keys& keys) {
    EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    EVP_PKEY* key = nullptr;
    bool ok = context != nullptr && EVP_PKEY_keygen_init(context) > 0 &&
              EVP_PKEY_CTX_set_group_name(context, "prime256v1") > 0 &&
              EVP_PKEY_keygen(context, &key) > 0;
    if (ok) {
        unsigned char* public_key = nullptr;
        const size_t public_length =
            EVP_PKEY_get1_encoded_public_key(key, &public_key);
        BIGNUM* private_key = nullptr;
        ok = public_length == 65 && public_key != nullptr &&
             EVP_PKEY_get_bn_param(key, OSSL_PKEY_PARAM_PRIV_KEY, &private_key) > 0;
        if (ok) {
            keys.public_key.assign(public_key, public_key + public_length);
            keys.private_key.resize(32);
            ok = BN_bn2binpad(private_key, keys.private_key.data(), 32) == 32;
        }
        OPENSSL_free(public_key);
        BN_free(private_key);
    }
    EVP_PKEY_free(key);
    EVP_PKEY_CTX_free(context);
    return ok;
}

struct mock_server {
    int listener = -1;
    int port = 0;
    std::atomic<bool> received{false};
    std::thread thread;

    bool start() {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        if (listener < 0) return false;
        int reuse = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            return false;
        }
        socklen_t address_length = sizeof(address);
        if (getsockname(listener, reinterpret_cast<sockaddr*>(&address),
                        &address_length) != 0) {
            return false;
        }
        port = ntohs(address.sin_port);
        if (listen(listener, 1) != 0) return false;
        thread = std::thread([this]() {
            const int client = accept(listener, nullptr, nullptr);
            if (client < 0) return;
            char buffer[8192];
            std::string request;
            while (request.find("\r\n\r\n") == std::string::npos) {
                const ssize_t count = recv(client, buffer, sizeof(buffer), 0);
                if (count <= 0) break;
                request.append(buffer, static_cast<size_t>(count));
            }
            received.store(!request.empty(), std::memory_order_relaxed);
            const char response[] =
                "HTTP/1.1 201 Created\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            (void)send(client, response, sizeof(response) - 1, 0);
            close(client);
        });
        return true;
    }

    void stop() {
        if (listener >= 0) {
            shutdown(listener, SHUT_RDWR);
            close(listener);
            listener = -1;
        }
        if (thread.joinable()) thread.join();
    }
};

}  // namespace

int main() {
    curl_global_init(CURL_GLOBAL_DEFAULT);

    p256_keys vapid;
    p256_keys subscription_key;
    if (!generate_p256(vapid) || !generate_p256(subscription_key)) {
        std::cerr << "push_sender_test: key generation failed" << std::endl;
        curl_global_cleanup();
        return 1;
    }

    unsigned char auth_secret[16];
    if (RAND_bytes(auth_secret, sizeof(auth_secret)) != 1) {
        std::cerr << "push_sender_test: random auth secret failed" << std::endl;
        curl_global_cleanup();
        return 1;
    }

    nlohmann::json config = {
        {"vapid",
         {{"current", "test"},
          {"keys",
           {{"test",
             {{"public", base64url(vapid.public_key.data(), vapid.public_key.size())},
              {"private", base64url(vapid.private_key.data(),
                                    vapid.private_key.size())}}}}}}},
        {"sub", "mailto:test@example.com"},
        {"default_ttl", 60},
    };
    chat::PushSender::instance().configure(config);

    mock_server server;
    if (!server.start()) {
        std::cerr << "push_sender_test: mock server failed" << std::endl;
        curl_global_cleanup();
        return 1;
    }

    chat::push_subscription subscription;
    subscription.endpoint =
        "http://127.0.0.1:" + std::to_string(server.port) + "/push";
    subscription.p256dh =
        base64url(subscription_key.public_key.data(),
                  subscription_key.public_key.size());
    subscription.auth = base64url(auth_secret, sizeof(auth_secret));
    subscription.scheme = "http";
    subscription.host = "127.0.0.1";
    subscription.port = server.port;
    subscription.resolved_ip = "127.0.0.1";
    subscription.audience = "http://127.0.0.1:" + std::to_string(server.port);
    subscription.test_endpoint = true;

    chat::push_message message;
    message.title = "Test";
    message.body = "Notifications set up.";
    message.chat_id = "c_test";
    message.message_id = "m_test";
    message.message_seq = 7;
    message.timestamp_ms = 1700000000000LL;
    message.summary = "{count} new messages";
    message.more_suffix = "(+{count})";
    message.icon = "/images/ui/push/icon.png";
    message.badge = "/images/ui/push/badge.png";
    message.preview_enabled = false;
    message.url = "/#/activity/chat/c_test/message/m_test?seq=7";
    message.notification_id = "ntf_test";
    message.notification_kind = "support_reply";
    message.tag = "ntf_test";
    message.character_id = "42";

    const std::string payload = chat::make_push_payload_json(message);
    const nlohmann::json parsed = nlohmann::json::parse(payload);
    if (parsed.value("title", "") != "Test" ||
        parsed.value("body", "") != "Notifications set up." ||
        parsed.value("chat_id", "") != "c_test" ||
        parsed.value("message_id", "") != "m_test" ||
        parsed.value("message_seq", 0) != 7 ||
        parsed.value("timestamp", 0LL) != 1700000000000LL ||
        parsed.value("summary", "") != "{count} new messages" ||
        parsed.value("more_suffix", "") != "(+{count})" ||
        parsed.value("icon", "") != "/images/ui/push/icon.png" ||
        parsed.value("badge", "") != "/images/ui/push/badge.png" ||
        parsed.value("preview_enabled", true) != false ||
        parsed.value("url", "") != "/#/activity/chat/c_test/message/m_test?seq=7" ||
        parsed.value("notification_id", "") != "ntf_test" ||
        parsed.value("notification_kind", "") != "support_reply" ||
        parsed.value("tag", "") != "ntf_test" ||
        parsed.contains("character_id")) {
        std::cerr << "push_sender_test: payload envelope mismatch: " << payload
                  << std::endl;
        return 1;
    }

    chat::push_message no_message_id;
    no_message_id.body = "x";
    if (chat::make_push_payload_json(no_message_id).find("message_id") !=
        std::string::npos) {
        std::cerr << "push_sender_test: empty message_id was serialized"
                  << std::endl;
        return 1;
    }

    chat::push_message invalid_utf8;
    invalid_utf8.body = "bad";
    invalid_utf8.body.push_back(static_cast<char>(0xFF));
    try {
        (void)chat::make_push_payload_json(invalid_utf8);
    } catch (...) {
        std::cerr << "push_sender_test: invalid UTF-8 payload threw"
                  << std::endl;
        return 1;
    }

    chat::push_subscription unknown_key = subscription;
    unknown_key.vapid_key_id = "retired";
    const chat::push_send_result missing_key =
        chat::PushSender::instance().send(unknown_key, message, 3000);
    if (missing_key.outcome != chat::PushSender::outcome::key_missing) {
        std::cerr << "push_sender_test: unknown key id was not rejected"
                  << std::endl;
        server.stop();
        curl_global_cleanup();
        return 1;
    }

    const chat::push_send_result result =
        chat::PushSender::instance().send(subscription, message, 3000);
    server.stop();

    const bool ok = result.outcome == chat::PushSender::outcome::ok &&
                    result.http_status == 201 &&
                    server.received.load(std::memory_order_relaxed);
    if (!ok) {
        std::cerr << "push_sender_test: outcome="
                  << static_cast<int>(result.outcome)
                  << " http=" << result.http_status
                  << " curl=" << result.curl_code
                  << " received=" << server.received.load() << std::endl;
        curl_global_cleanup();
        return 1;
    }

    std::cout << "push_sender_test: PASS http=" << result.http_status
              << " ms=" << result.elapsed_ms << std::endl;
    curl_global_cleanup();
    return 0;
}
