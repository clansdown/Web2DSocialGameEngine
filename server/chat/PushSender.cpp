#include "chat/PushSender.hpp"

#define OPENSSL_SUPPRESS_DEPRECATED 1

#include <curl/curl.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <vector>

namespace chat {

namespace {

using bytes = std::vector<unsigned char>;

std::string b64url_encode(const unsigned char* data, size_t len) {
    std::string out;
    out.resize(4 * ((len + 2) / 3));
    int written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), data,
                                  static_cast<int>(len));
    out.resize(written);
    for (char& c : out) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    while (!out.empty() && out.back() == '=') out.pop_back();
    return out;
}

bytes b64url_decode(const std::string& input) {
    std::string padded = input;
    for (char& c : padded) {
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
    }
    while (padded.size() % 4 != 0) padded.push_back('=');
    bytes out(padded.size());
    int written = EVP_DecodeBlock(out.data(), reinterpret_cast<const unsigned char*>(padded.data()),
                                  static_cast<int>(padded.size()));
    if (written < 0) return {};
    size_t padding = 0;
    if (!padded.empty() && padded.back() == '=') padding++;
    if (padded.size() >= 2 && padded[padded.size() - 2] == '=') padding++;
    out.resize(static_cast<size_t>(written) - padding);
    return out;
}

bytes hmac_sha256(const bytes& key, const bytes& data) {
    bytes out(32);
    unsigned int len = 32;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data.data(), data.size(),
         out.data(), &len);
    out.resize(len);
    return out;
}

bytes hkdf_expand(const bytes& prk, const bytes& info, size_t length) {
    bytes out;
    bytes block;
    unsigned char counter = 1;
    while (out.size() < length) {
        bytes input = block;
        input.insert(input.end(), info.begin(), info.end());
        input.push_back(counter++);
        block = hmac_sha256(prk, input);
        out.insert(out.end(), block.begin(), block.end());
    }
    out.resize(length);
    return out;
}

EVP_PKEY* generate_p256() {
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    if (!ctx) return nullptr;
    EVP_PKEY* key = nullptr;
    if (EVP_PKEY_keygen_init(ctx) <= 0 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1) <= 0 ||
        EVP_PKEY_keygen(ctx, &key) <= 0) {
        key = nullptr;
    }
    EVP_PKEY_CTX_free(ctx);
    return key;
}

bool p256_public_from_private(const bytes& private_bytes, bytes& public_bytes) {
    if (private_bytes.size() != 32) return false;

    bool ok = false;
    EC_GROUP* group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
    BN_CTX* bn_context = BN_CTX_new();
    BIGNUM* private_key = BN_bin2bn(private_bytes.data(),
                                    static_cast<int>(private_bytes.size()), nullptr);
    EC_POINT* point = group ? EC_POINT_new(group) : nullptr;
    if (group && bn_context && private_key && point &&
        EC_POINT_mul(group, point, private_key, nullptr, nullptr, bn_context) == 1) {
        public_bytes.resize(65);
        const size_t written = EC_POINT_point2oct(
            group, point, POINT_CONVERSION_UNCOMPRESSED, public_bytes.data(),
            public_bytes.size(), bn_context);
        public_bytes.resize(written);
        ok = written == 65 && public_bytes[0] == 0x04;
    }
    EC_POINT_free(point);
    BN_free(private_key);
    BN_CTX_free(bn_context);
    EC_GROUP_free(group);
    return ok;
}

EVP_PKEY* import_p256_public(const bytes& public_bytes) {
    if (public_bytes.size() != 65 || public_bytes[0] != 0x04) return nullptr;

    EVP_PKEY* key = nullptr;
    OSSL_PARAM_BLD* builder = OSSL_PARAM_BLD_new();
    OSSL_PARAM* params = nullptr;
    EVP_PKEY_CTX* context = nullptr;
    if (!builder) return nullptr;
    if (OSSL_PARAM_BLD_push_utf8_string(builder, OSSL_PKEY_PARAM_GROUP_NAME,
                                        "prime256v1", 0) == 1 &&
        OSSL_PARAM_BLD_push_octet_string(builder, OSSL_PKEY_PARAM_PUB_KEY,
                                         public_bytes.data(), public_bytes.size()) == 1) {
        params = OSSL_PARAM_BLD_to_param(builder);
    }
    context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    if (params && context && EVP_PKEY_fromdata_init(context) > 0 &&
        EVP_PKEY_fromdata(context, &key, EVP_PKEY_PUBLIC_KEY, params) <= 0) {
        key = nullptr;
    }
    EVP_PKEY_CTX_free(context);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(builder);
    return key;
}

EVP_PKEY* import_p256_keypair(const bytes& private_bytes, const bytes& public_bytes) {
    if (private_bytes.size() != 32 || public_bytes.size() != 65 ||
        public_bytes[0] != 0x04) {
        return nullptr;
    }

    EVP_PKEY* key = nullptr;
    OSSL_PARAM_BLD* builder = OSSL_PARAM_BLD_new();
    OSSL_PARAM* params = nullptr;
    EVP_PKEY_CTX* context = nullptr;
    BIGNUM* private_key = BN_bin2bn(private_bytes.data(),
                                    static_cast<int>(private_bytes.size()), nullptr);
    if (builder && private_key) {
        if (OSSL_PARAM_BLD_push_utf8_string(builder, OSSL_PKEY_PARAM_GROUP_NAME,
                                            "prime256v1", 0) == 1 &&
            OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_PRIV_KEY,
                                   private_key) == 1 &&
            OSSL_PARAM_BLD_push_octet_string(builder, OSSL_PKEY_PARAM_PUB_KEY,
                                             public_bytes.data(),
                                             public_bytes.size()) == 1) {
            params = OSSL_PARAM_BLD_to_param(builder);
        }
    }
    context = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
    if (params && context && EVP_PKEY_fromdata_init(context) > 0 &&
        EVP_PKEY_fromdata(context, &key, EVP_PKEY_KEYPAIR, params) <= 0) {
        key = nullptr;
    }
    EVP_PKEY_CTX_free(context);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(builder);
    BN_free(private_key);
    return key;
}

bytes aes128gcm_encrypt(const bytes& key, const bytes& nonce, const bytes& plaintext) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    bytes out(plaintext.size() + 16);
    int len = 0;
    int total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), nullptr, nullptr, nullptr) == 1;
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()),
                                   nullptr) == 1;
    ok = ok && EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1;
    if (ok) {
        ok = EVP_EncryptUpdate(ctx, out.data(), &len, plaintext.data(),
                               static_cast<int>(plaintext.size())) == 1;
        total = len;
    }
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, out.data() + total, &len) == 1;
        total += len;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, out.data() + total) == 1;
        total += 16;
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return {};
    out.resize(total);
    return out;
}

bytes ecdsa_der_to_raw(const unsigned char* der, size_t der_len) {
    const unsigned char* p = der;
    ECDSA_SIG* sig = d2i_ECDSA_SIG(nullptr, &p, static_cast<long>(der_len));
    if (!sig) return {};
    const BIGNUM* r = nullptr;
    const BIGNUM* s = nullptr;
    ECDSA_SIG_get0(sig, &r, &s);
    bytes raw(64);
    BN_bn2binpad(r, raw.data(), 32);
    BN_bn2binpad(s, raw.data() + 32, 32);
    ECDSA_SIG_free(sig);
    return raw;
}

std::string endpoint_origin(const std::string& endpoint) {
    size_t scheme = endpoint.find("://");
    if (scheme == std::string::npos) return endpoint;
    size_t path = endpoint.find('/', scheme + 3);
    if (path == std::string::npos) return endpoint;
    return endpoint.substr(0, path);
}

std::string format_ip_for_resolve(const std::string& ip) {
    if (ip.find(':') != std::string::npos) return "[" + ip + "]";
    return ip;
}

std::string curl_resolve_entry(const std::string& host, int port,
                               const std::string& resolved_ip) {
    return format_ip_for_resolve(host) + ":" + std::to_string(port) + ":" +
           format_ip_for_resolve(resolved_ip);
}

size_t write_callback(char* ptr, size_t size, size_t nmemb, void* userdata) {
    (void)ptr;
    (void)userdata;
    return size * nmemb;
}

}  // namespace

std::string make_push_payload_json(const push_message& message) {
    nlohmann::json payload;
    payload["title"] = message.title;
    payload["body"] = message.body;
    payload["summary"] = message.summary;
    payload["more_suffix"] = message.more_suffix;
    payload["icon"] = message.icon;
    payload["badge"] = message.badge;
    payload["chat_id"] = message.chat_id;
    if (!message.message_id.empty()) payload["message_id"] = message.message_id;
    if (message.message_seq > 0) payload["message_seq"] = message.message_seq;
    if (message.timestamp_ms > 0) payload["timestamp"] = message.timestamp_ms;
    payload["preview_enabled"] = message.preview_enabled;
    payload["url"] = message.url;
    if (!message.notification_id.empty()) {
        payload["notification_id"] = message.notification_id;
    }
    if (!message.notification_kind.empty()) {
        payload["notification_kind"] = message.notification_kind;
    }
    if (!message.tag.empty()) payload["tag"] = message.tag;
    // Replace invalid UTF-8 instead of throwing. The service worker expects a
    // JSON object; a thrown dump() would silently lose the notification.
    return payload.dump(-1, ' ', false,
                        nlohmann::json::error_handler_t::replace);
}

void PushSender::configure(const nlohmann::json& push_config) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto disable = [this](const char* reason) {
        vapid_keys_.clear();
        current_key_id_.clear();
        notification_icon_.clear();
        notification_badge_.clear();
        std::cout << "[Push] disabled: " << reason << std::endl;
    };

    if (!push_config.is_object()) {
        disable("push.json is missing or invalid");
        return;
    }

    if (!push_config.contains("sub") || !push_config["sub"].is_string()) {
        disable("'sub' must be a string");
        return;
    }
    {
        const std::string subject = push_config["sub"].get<std::string>();
        if (subject.empty() || (subject.rfind("mailto:", 0) != 0 &&
                                subject.rfind("https://", 0) != 0)) {
            disable("'sub' must be a mailto: or https:// URI");
            return;
        }
        vapid_subject_ = subject;
    }
    if (!push_config.contains("default_ttl") ||
        !push_config["default_ttl"].is_number_integer()) {
        disable("'default_ttl' must be a positive integer");
        return;
    }
    {
        const int ttl = push_config["default_ttl"].get<int>();
        if (ttl <= 0) {
            disable("'default_ttl' must be a positive integer");
            return;
        }
        ttl_ = ttl;
    }

    std::string icon;
    std::string badge;
    if (push_config.contains("notification") && push_config["notification"].is_object()) {
        const auto& notification = push_config["notification"];
        if (notification.contains("icon") && notification["icon"].is_string()) {
            icon = notification["icon"].get<std::string>();
        }
        if (notification.contains("badge") && notification["badge"].is_string()) {
            badge = notification["badge"].get<std::string>();
        }
    }

    if (!push_config.contains("vapid") || !push_config["vapid"].is_object()) {
        disable("push.json has no vapid object");
        return;
    }
    const auto& vapid = push_config["vapid"];
    if (!vapid.contains("current") || !vapid["current"].is_string()) {
        disable("vapid.current must be a non-empty string");
        return;
    }
    const std::string current = vapid["current"].get<std::string>();
    if (current.empty()) {
        disable("vapid.current is empty");
        return;
    }
    if (!vapid.contains("keys") || !vapid["keys"].is_object()) {
        disable("vapid.keys must be an object");
        return;
    }

    std::map<std::string, vapid_key_material> keys;
    for (auto it = vapid["keys"].begin(); it != vapid["keys"].end(); ++it) {
        if (!it.value().is_object()) continue;
        if (!it.value().contains("public") || !it.value()["public"].is_string() ||
            !it.value().contains("private") || !it.value()["private"].is_string()) {
            continue;
        }
        const std::string public_key = it.value()["public"].get<std::string>();
        const std::string private_key = it.value()["private"].get<std::string>();
        if (public_key.empty() || private_key.empty()) continue;
        const bytes public_bytes = b64url_decode(public_key);
        const bytes private_bytes = b64url_decode(private_key);
        if (public_bytes.size() != 65 || public_bytes[0] != 0x04 ||
            private_bytes.size() != 32) {
            std::cout << "[Push] ignoring invalid key_id=" << it.key() << std::endl;
            continue;
        }
        keys[it.key()] = vapid_key_material{public_key, private_key};
    }

    const auto selected = keys.find(current);
    if (selected == keys.end()) {
        disable("vapid.current does not name a valid key in vapid.keys");
        return;
    }

    vapid_keys_ = std::move(keys);
    current_key_id_ = current;
    notification_icon_ = std::move(icon);
    notification_badge_ = std::move(badge);
    std::cout << "[Push] configured key_id=" << current_key_id_
              << " keys=" << vapid_keys_.size() << std::endl;
}

push_send_result PushSender::send(const push_subscription& subscription,
                                  const push_message& message, int timeout_ms) {
    const auto started = std::chrono::steady_clock::now();
    std::string vapid_public;
    std::string vapid_private_encoded;
    std::string vapid_subject;
    std::string selected_key_id;
    int ttl = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (vapid_keys_.find(current_key_id_) == vapid_keys_.end()) {
            return push_send_result{outcome::not_configured};
        }
        selected_key_id = subscription.vapid_key_id.empty()
            ? current_key_id_
            : subscription.vapid_key_id;
        const auto selected = vapid_keys_.find(selected_key_id);
        if (selected == vapid_keys_.end()) {
            return push_send_result{outcome::key_missing};
        }
        vapid_public = selected->second.public_key;
        vapid_private_encoded = selected->second.private_key;
        vapid_subject = vapid_subject_;
        ttl = ttl_;
    }

    bytes ua_public = b64url_decode(subscription.p256dh);
    bytes auth_secret = b64url_decode(subscription.auth);
    bytes vapid_private = b64url_decode(vapid_private_encoded);
    bytes vapid_public_bytes = b64url_decode(vapid_public);
    if (ua_public.size() != 65 || ua_public[0] != 0x04 || auth_secret.empty()) {
        // Corrupt subscription material can never become valid.
        return push_send_result{outcome::gone};
    }
    if (vapid_private.size() != 32 || vapid_public_bytes.size() != 65 ||
        vapid_public_bytes[0] != 0x04) {
        return push_send_result{outcome::retryable};
    }

    bytes derived_public;
    if (!p256_public_from_private(vapid_private, derived_public) ||
        derived_public != vapid_public_bytes) {
        return push_send_result{outcome::retryable};
    }

    EVP_PKEY* as_key = generate_p256();
    if (!as_key) return push_send_result{outcome::retryable};
    unsigned char* encoded_public = nullptr;
    const size_t as_public_len =
        EVP_PKEY_get1_encoded_public_key(as_key, &encoded_public);
    if (as_public_len != 65 || encoded_public == nullptr || encoded_public[0] != 0x04) {
        OPENSSL_free(encoded_public);
        EVP_PKEY_free(as_key);
        return push_send_result{outcome::retryable};
    }
    bytes as_public(encoded_public, encoded_public + as_public_len);
    OPENSSL_free(encoded_public);

    EVP_PKEY* ua_key = import_p256_public(ua_public);
    if (!ua_key) {
        EVP_PKEY_free(as_key);
        return push_send_result{outcome::gone};
    }
    EVP_PKEY_CTX* derive_ctx = EVP_PKEY_CTX_new(as_key, nullptr);
    bytes shared_secret;
    bool derive_ok = false;
    if (derive_ctx && EVP_PKEY_derive_init(derive_ctx) == 1 &&
        EVP_PKEY_derive_set_peer(derive_ctx, ua_key) == 1) {
        size_t secret_len = 0;
        if (EVP_PKEY_derive(derive_ctx, nullptr, &secret_len) == 1) {
            shared_secret.resize(secret_len);
            derive_ok = EVP_PKEY_derive(derive_ctx, shared_secret.data(), &secret_len) == 1;
            shared_secret.resize(secret_len);
        }
    }
    EVP_PKEY_CTX_free(derive_ctx);
    EVP_PKEY_free(ua_key);
    EVP_PKEY_free(as_key);
    if (!derive_ok) return push_send_result{outcome::retryable};

    // RFC 8291: IKM = HKDF-Expand(HKDF-Extract(auth_secret, shared_secret),
    //                             "WebPush: info\0" || ua_public || as_public, 32)
    bytes prk_key = hmac_sha256(auth_secret, shared_secret);
    bytes info = {'W', 'e', 'b', 'P', 'u', 's', 'h', ':', ' ', 'i', 'n', 'f', 'o', 0};
    info.insert(info.end(), ua_public.begin(), ua_public.end());
    info.insert(info.end(), as_public.begin(), as_public.end());
    bytes ikm = hkdf_expand(prk_key, info, 32);

    bytes salt(16);
    if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
        return push_send_result{outcome::retryable};
    }
    bytes prk = hmac_sha256(salt, ikm);
    bytes cek_info = {'C', 'o', 'n', 't', 'e', 'n', 't', '-', 'E', 'n', 'c', 'o', 'd', 'i', 'n',
                      'g', ':', ' ', 'a', 'e', 's', '1', '2', '8', 'g', 'c', 'm', 0};
    bytes nonce_info = {'C', 'o', 'n', 't', 'e', 'n', 't', '-', 'E', 'n', 'c', 'o', 'd', 'i',
                        'n', 'g', ':', ' ', 'n', 'o', 'n', 'c', 'e', 0};
    bytes cek = hkdf_expand(prk, cek_info, 16);
    bytes nonce = hkdf_expand(prk, nonce_info, 12);

    const std::string plaintext_payload = make_push_payload_json(message);
    bytes plaintext(plaintext_payload.begin(), plaintext_payload.end());
    plaintext.push_back(0x02);  // last-record padding delimiter
    bytes ciphertext = aes128gcm_encrypt(cek, nonce, plaintext);
    if (ciphertext.empty()) return push_send_result{outcome::retryable};

    bytes record;
    record.insert(record.end(), salt.begin(), salt.end());
    uint32_t record_size = 4096;
    record.push_back(static_cast<unsigned char>((record_size >> 24) & 0xFF));
    record.push_back(static_cast<unsigned char>((record_size >> 16) & 0xFF));
    record.push_back(static_cast<unsigned char>((record_size >> 8) & 0xFF));
    record.push_back(static_cast<unsigned char>(record_size & 0xFF));
    record.push_back(static_cast<unsigned char>(as_public.size()));
    record.insert(record.end(), as_public.begin(), as_public.end());
    record.insert(record.end(), ciphertext.begin(), ciphertext.end());

    // VAPID JWT (ES256).
    std::string header = b64url_encode(
        reinterpret_cast<const unsigned char*>(R"({"typ":"JWT","alg":"ES256"})"),
        std::strlen(R"({"typ":"JWT","alg":"ES256"})"));
    const std::string audience = subscription.audience.empty()
        ? endpoint_origin(subscription.endpoint)
        : subscription.audience;
    nlohmann::json payload = {{"aud", audience},
                              {"exp", static_cast<int64_t>(std::time(nullptr)) + 43200},
                              {"sub", vapid_subject}};
    std::string payload_str = payload.dump(
        -1, ' ', false, nlohmann::json::error_handler_t::replace);
    std::string signing_input =
        header + "." + b64url_encode(reinterpret_cast<const unsigned char*>(payload_str.data()),
                                     payload_str.size());

    EVP_PKEY* vapid_key = import_p256_keypair(vapid_private, vapid_public_bytes);
    if (!vapid_key) return push_send_result{outcome::retryable};
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    bytes der_sig;
    bool sign_ok = false;
    if (md && EVP_DigestSignInit(md, nullptr, EVP_sha256(), nullptr, vapid_key) == 1) {
        size_t sig_len = 0;
        if (EVP_DigestSign(md, nullptr, &sig_len,
                           reinterpret_cast<const unsigned char*>(signing_input.data()),
                           signing_input.size()) == 1) {
            der_sig.resize(sig_len);
            sign_ok = EVP_DigestSign(md, der_sig.data(), &sig_len,
                                     reinterpret_cast<const unsigned char*>(signing_input.data()),
                                     signing_input.size()) == 1;
            der_sig.resize(sig_len);
        }
    }
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(vapid_key);
    if (!sign_ok) return push_send_result{outcome::retryable};
    bytes raw_sig = ecdsa_der_to_raw(der_sig.data(), der_sig.size());
    if (raw_sig.size() != 64) return push_send_result{outcome::retryable};
    std::string jwt = signing_input + "." + b64url_encode(raw_sig.data(), raw_sig.size());
    std::string authorization =
        "vapid t=" + jwt + ",k=" + vapid_public;

    CURL* curl = curl_easy_init();
    if (!curl) return push_send_result{outcome::retryable};
    std::string ttl_str = std::to_string(ttl);
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Encoding: aes128gcm");
    headers = curl_slist_append(headers, "Content-Type: application/octet-stream");
    headers = curl_slist_append(headers, ("TTL: " + ttl_str).c_str());
    headers = curl_slist_append(headers, ("Authorization: " + authorization).c_str());
    struct curl_slist* resolve_entries = nullptr;
    if (!subscription.resolved_ip.empty()) {
        resolve_entries = curl_slist_append(
            resolve_entries,
            curl_resolve_entry(subscription.host, subscription.port,
                               subscription.resolved_ip).c_str());
        curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve_entries);
    }

    const char* protocols = subscription.test_endpoint ? "http,https" : "https";
    const long timeout = static_cast<long>(std::max(100, timeout_ms));

    curl_easy_setopt(curl, CURLOPT_URL, subscription.endpoint.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, reinterpret_cast<const char*>(record.data()));
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(record.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, std::min(timeout, 3000L));
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 0L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, protocols);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Ravenest/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode result = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    if (resolve_entries) curl_slist_free_all(resolve_entries);
    curl_easy_cleanup(curl);

    push_send_result send_result;
    send_result.http_status = http_code;
    send_result.curl_code = static_cast<int>(result);
    send_result.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - started)
                                 .count();
    if (result != CURLE_OK) {
        send_result.outcome = outcome::retryable;
    } else if (http_code == 404 || http_code == 410) {
        send_result.outcome = outcome::gone;
    } else if (http_code >= 200 && http_code < 300) {
        send_result.outcome = outcome::ok;
    } else {
        send_result.outcome = outcome::retryable;
    }
    return send_result;
}

}  // namespace chat
